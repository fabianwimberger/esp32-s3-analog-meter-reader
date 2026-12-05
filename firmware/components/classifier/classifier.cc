#include "classifier.h"

#include <math.h>

#include "esp_heap_caps.h"
#include "esp_log.h"

#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/micro/schema/schema_generated.h"

static const char *TAG = "classifier";

// The reference model's ops (PACK/STRIDED_SLICE/SHAPE come from how
// Keras lowers Flatten, see tools/train_digit_classifier) plus the ones
// other small Keras CNN exports commonly add (depthwise convs, global
// average pooling, float I/O wrappers), so an uploaded model isn't
// rejected over a routine op.
constexpr int kNumOps = 22;

// Each model is first planned in a generous arena to learn exactly what
// it needs, then gets an arena of that size. Arenas live in PSRAM:
// measured on the XIAO, SRAM was no faster with the 64 KB data cache,
// and internal RAM is what WiFi and the HTTP server run out of.
constexpr size_t kProbeArenaSize = 1024 * 1024;
// Covers the interpreter's own alignment of the arena start.
constexpr size_t kArenaSlack = 64;

// Largest output either model type has (the 11-way digit head).
constexpr int kMaxOutputs = 11;

struct classifier {
    tflite::MicroMutableOpResolver<kNumOps> *resolver;
    tflite::MicroInterpreter *interpreter;
    uint8_t *tensor_arena;
    TfLiteTensor *input;
    TfLiteTensor *output;
    classifier_type_t type;
    // Pixel (0-255) -> quantized input value (int8 stored as its bit
    // pattern), from the input tensor's own scale/zero point.
    uint8_t input_lut[256];
};

static void add_ops(tflite::MicroMutableOpResolver<kNumOps> *resolver)
{
    resolver->AddConv2D();
    resolver->AddMaxPool2D();
    resolver->AddPack();
    resolver->AddStridedSlice();
    resolver->AddShape();
    resolver->AddReshape();
    resolver->AddFullyConnected();
    resolver->AddSoftmax();
    resolver->AddDepthwiseConv2D();
    resolver->AddAveragePool2D();
    resolver->AddMean();
    resolver->AddAdd();
    resolver->AddMul();
    resolver->AddQuantize();
    resolver->AddDequantize();
    resolver->AddLogistic();
    resolver->AddRelu();
    resolver->AddRelu6();
    resolver->AddLeakyRelu();
    resolver->AddHardSwish();
    resolver->AddPad();
    resolver->AddConcatenation();
}

static tflite::MicroInterpreter *try_allocate(const tflite::Model *model, const tflite::MicroOpResolver &resolver,
                                              uint8_t *arena, size_t arena_size)
{
    auto *interpreter = new tflite::MicroInterpreter(model, resolver, arena, arena_size);
    if (interpreter->AllocateTensors() != kTfLiteOk) {
        delete interpreter;
        return nullptr;
    }
    return interpreter;
}

static tflite::MicroInterpreter *try_arena(const tflite::Model *model, const tflite::MicroOpResolver &resolver,
                                           size_t size, uint32_t caps, uint8_t **out_arena)
{
    *out_arena = static_cast<uint8_t *>(heap_caps_malloc(size, caps | MALLOC_CAP_8BIT));
    if (*out_arena == nullptr) {
        return nullptr;
    }
    tflite::MicroInterpreter *interpreter = try_allocate(model, resolver, *out_arena, size);
    if (interpreter == nullptr) {
        heap_caps_free(*out_arena);
        *out_arena = nullptr;
    }
    return interpreter;
}

static tflite::MicroInterpreter *place_arena(const tflite::Model *model, const tflite::MicroOpResolver &resolver,
                                             uint8_t **out_arena, size_t *out_size)
{
    uint8_t *probe = nullptr;
    tflite::MicroInterpreter *interpreter = try_arena(model, resolver, kProbeArenaSize, MALLOC_CAP_SPIRAM, &probe);
    if (interpreter == nullptr) {
        return nullptr;
    }
    size_t need = interpreter->arena_used_bytes() + kArenaSlack;
    delete interpreter;
    heap_caps_free(probe);

    *out_size = need;
    return try_arena(model, resolver, need, MALLOC_CAP_SPIRAM, out_arena);
}

// The trainer quantizes weights and both ends (models/common/torch_export.py),
// but older exports carry float in/out, so both types are accepted and the
// input LUT only exists for the quantized one.
static bool is_io_type(TfLiteType type)
{
    return type == kTfLiteInt8 || type == kTfLiteFloat32;
}

static void build_input_lut(classifier *c)
{
    const TfLiteTensor *in = c->input;
    for (int p = 0; p < 256; p++) {
        int q = static_cast<int>(lroundf(p / in->params.scale)) + in->params.zero_point;
        q = q < -128 ? -128 : (q > 127 ? 127 : q);
        c->input_lut[p] = static_cast<uint8_t>(q);
    }
}

static float dequantize(const TfLiteTensor *tensor, int index)
{
    if (tensor->type == kTfLiteFloat32) {
        return tensor->data.f[index];
    }
    return (tensor->data.int8[index] - tensor->params.zero_point) * tensor->params.scale;
}

extern "C" esp_err_t classifier_create(const uint8_t *model_data, size_t model_len, classifier_type_t expected_type,
                                       classifier_t **out)
{
    // Uploaded models come straight from flash: reject a corrupt or
    // truncated flatbuffer here instead of letting the interpreter walk it.
    flatbuffers::Verifier verifier(model_data, model_len);
    if (!tflite::VerifyModelBuffer(verifier)) {
        ESP_LOGE(TAG, "not a valid .tflite flatbuffer (%u bytes)", (unsigned)model_len);
        return ESP_ERR_INVALID_ARG;
    }

    const tflite::Model *model = tflite::GetModel(model_data);
    if (model->version() != TFLITE_SCHEMA_VERSION) {
        ESP_LOGE(TAG, "model schema version %u != supported %d",
                 (unsigned)model->version(), TFLITE_SCHEMA_VERSION);
        return ESP_ERR_INVALID_VERSION;
    }

    classifier *c = new classifier();
    c->resolver = new tflite::MicroMutableOpResolver<kNumOps>();
    add_ops(c->resolver);

    size_t arena_size = 0;
    c->interpreter = place_arena(model, *c->resolver, &c->tensor_arena, &arena_size);
    if (c->interpreter == nullptr) {
        ESP_LOGE(TAG, "AllocateTensors() failed -- unsupported op (see the message above) or model too large");
        classifier_destroy(c);
        return ESP_ERR_NOT_SUPPORTED;
    }

    c->input = c->interpreter->input(0);
    c->output = c->interpreter->output(0);
    const TfLiteIntArray *in_dims = c->input->dims;
    // NHWC: dims are [batch, height, width, channels].
    if (in_dims->size != 4 || in_dims->data[0] != 1 || (in_dims->data[3] != 1 && in_dims->data[3] != 3) ||
        !is_io_type(c->input->type) ||
        (c->input->type != kTfLiteFloat32 && c->input->params.scale <= 0.0f)) {
        ESP_LOGE(TAG, "unsupported input tensor: need [1,H,W,1|3] int8 or float32");
        classifier_destroy(c);
        return ESP_ERR_NOT_SUPPORTED;
    }
    int output_size = c->output->dims->data[c->output->dims->size - 1];
    int wanted_outputs = classifier_output_count(expected_type);
    if (output_size != wanted_outputs || !is_io_type(c->output->type)) {
        ESP_LOGE(TAG, "model has %d outputs of the wrong kind, the slot needs %d", output_size, wanted_outputs);
        classifier_destroy(c);
        return ESP_ERR_NOT_SUPPORTED;
    }

    int input_height = in_dims->data[1];
    int input_width = in_dims->data[2];
    c->type = expected_type;
    if (c->input->type == kTfLiteInt8) {
        build_input_lut(c);
    }

    ESP_LOGI(TAG, "model loaded: type=%d input=%dx%dx%d output=%d values, %u byte arena", (int)c->type, input_width,
             input_height, in_dims->data[3], output_size, (unsigned)arena_size);

    *out = c;
    return ESP_OK;
}

void classifier_input_shape(const classifier_t *c, int *width, int *height, int *channels)
{
    *width = c->input->dims->data[2];
    *height = c->input->dims->data[1];
    *channels = c->input->dims->data[3];
}

esp_err_t classifier_run(classifier_t *c, const uint8_t *image, classifier_result_t *out)
{
    int width, height, channels;
    classifier_input_shape(c, &width, &height, &channels);
    int pixel_count = width * height * channels;
    if (c->input->type == kTfLiteFloat32) {
        for (int i = 0; i < pixel_count; i++) {
            c->input->data.f[i] = image[i];
        }
    } else {
        for (int i = 0; i < pixel_count; i++) {
            c->input->data.int8[i] = static_cast<int8_t>(c->input_lut[image[i]]);
        }
    }

    if (c->interpreter->Invoke() != kTfLiteOk) {
        ESP_LOGE(TAG, "Invoke() failed");
        return ESP_FAIL;
    }

    int output_size = c->output->dims->data[c->output->dims->size - 1];
    float outputs[kMaxOutputs];
    for (int i = 0; i < output_size; i++) {
        outputs[i] = dequantize(c->output, i);
    }

    out->type = c->type;
    if (!classifier_decode(c->type, outputs, output_size, &out->value, &out->confidence)) {
        out->value = NAN;
        out->confidence = 0.0f;
    }
    return ESP_OK;
}

void classifier_destroy(classifier_t *c)
{
    if (c == nullptr) {
        return;
    }
    delete c->interpreter;
    delete c->resolver;
    heap_caps_free(c->tensor_arena);
    delete c;
}
