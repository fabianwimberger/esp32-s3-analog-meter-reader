---
icon: lucide/shield
---

# Security

Only the latest release on `main` gets security updates.

## Reporting a vulnerability

Do not open a public issue. Email [fabian.wimberger@proton.me](mailto:fabian.wimberger@proton.me). You can expect an acknowledgement within 48 hours, a timeline for a fix or mitigation within 7 days, and credit in the release notes unless you prefer to stay anonymous. The policy is [SECURITY.md](https://github.com/fabianwimberger/esp32-s3-analog-meter-reader/blob/main/SECURITY.md).

## What the device protects, and what not

Run it on a network you trust.

| Area | State |
|---|---|
| Web UI and API | Open until you [set a password](../configuration.md#security). Plain HTTP |
| Setup access points | Open WiFi. On first boot, anyone nearby can configure the device |
| Firmware and models | Not signed; no Secure Boot. Protected only by the web UI password |
| Stored data | WiFi and MQTT passwords are not encrypted in flash. The admin password is stored as a SHA-256 hash |
| MQTT, TFTP | No encryption. TFTP has no login |
