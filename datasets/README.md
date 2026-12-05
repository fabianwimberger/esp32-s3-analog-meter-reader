# datasets

Local working directory for procedurally generated training crops (gitignored). Regenerate anytime with the scripts in `models/scripts/`:

```sh
cd models
.venv/bin/python scripts/generate_digits.py --out ../datasets/digits/generated
.venv/bin/python scripts/render_dials_v2.py --out ../datasets/dials/generated
```

## Filename convention

The training loader parses the leading token of each filename as the label:

| Example | Meaning |
| --- | --- |
| `3_...jpg` | Digit class `3` |
| `N_...jpg` | Mid-roll, clipped, blank, or unreadable wheel (class `10`) |
| `46pct_...jpg` | Dial needle at step 46 of 100 (`165.6°` clockwise from top) |
