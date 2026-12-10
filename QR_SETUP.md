# Experimental DPP update

Firmware targets the callback-based ESP-IDF 5.x DPP API. Requires a core built with CONFIG_ESP_WIFI_DPP_SUPPORT=y and the ricmoo QRCode Arduino library. Stock Arduino core may not enable DPP; the guarded firmware falls back to Bluetooth and prints a diagnostic. Defining the macro manually does not enable the precompiled SDK. A custom Arduino-as-ESP-IDF-component build may be required. Newer event-based IDF APIs need adaptation.

Use ESP32C3 Dev Module, 4MB flash, a 4MB partition with at least 2MB app, USB CDC enabled. Existing saved mode remains; choose Settings > QR WiFi setup, or erase flash for first boot (deletes saved data). Scan using Android Wi-Fi Add device, not website camera. After Wi-Fi connects, enter Buddy pairing code on website. Hold touch 3 seconds or wait 3 minutes to fall back to Bluetooth. QR may be too small to scan on 0.96-inch OLED; serial prints actual DPP URI for debugging.

Not compiled or hardware tested. Existing backend security and BLE security limitations remain. Website backend unchanged.
