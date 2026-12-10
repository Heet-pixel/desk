# Buddy — synchronized web studio and ESP32-C3 firmware

## Local setup (Windows)
Install Node.js 18 or newer. Open a terminal in this folder, run `npm ci` then `npm start`. Open http://localhost:3000. Run `ipconfig` and find your computer's Wi-Fi IPv4 address. Allow Node through Windows Firewall on private networks. Phone and Buddy must use the same network for local testing.

## Flash firmware
Arduino IDE board: ESP32C3 Dev Module; USB CDC On Boot enabled. Install Adafruit GFX, Adafruit SSD1306 and ArduinoJson v7 (plus Adafruit BusIO if prompted). Open firmware/eyebuddy/eyebuddy.ino or the separately supplied code.ino (not both in the same sketch folder). Upload. OLED SDA=8, SCL=9, address 0x3C; touch OUT=4, active HIGH. Power components at 3.3 V.

## Pair
On first boot choose Online, scan the QR shown on Buddy with your phone camera, then pick your 2.4 GHz Wi-Fi on the setup page that opens (details in QR_SETUP.md). Server URL examples: https://your-site.onrender.com or http://192.168.1.50:3000. Pair the six-character code in the website. Settings autosave; Save explicitly sends them. Uploading a photo sets the home mode to Photo. Home mode can also be Eyes or Message (uses message text). Image editor defaults to Fill (cropping, no stretching). Photos are packed MSB-first into 1024 bytes. Latest downloaded photo and home mode are stored in ESP32 flash. The original group photo is the fallback. Updates are polled every 8 seconds, plus network/weather latency; games are not interrupted by updates.

## Touch
Home: tap for configured action, triple tap for angry if enabled, hold 600 ms for menu. Menu: tap next, hold select. Games: follow ready-screen hints; loss returns to menu. Hold 2 seconds to exit except Car Racing/Ping Pong where holding controls movement. Stopwatch: tap start/pause, hold reset. Timer: tap preset, hold start; tap pause/resume, hold cancel. Hold 2 seconds to exit utilities. Back to Home or 30 seconds of menu inactivity returns home. Wi-Fi setup is required on first boot; games work offline after setup.

## Hosting
Deploy this Node/Express project to a Node host such as Render or Railway. Build: npm ci; start: npm start. Use the host HTTPS URL in device setup. JSON data requires persistent storage; set DATA_FILE to an absolute path on a persistent disk. Free sleeping/ephemeral instances are only for demos. Cloudflare Workers is not a drop-in host for this Express/filesystem implementation.

## Security and testing
Prototype only: existing pairing code grants access to settings and photos, and firmware HTTPS skips certificate verification. Do not expose private photos or customer devices publicly until proper user/device authentication and certificate validation are implemented. The setup access point is open. JavaScript syntax checked; dependency installation was blocked by unavailable offline npm packages, so server integration was not run. Arduino CLI is unavailable; firmware has not been compiled or hardware-tested.

## Online/offline and Bluetooth setup
Upload firmware with ESP32 Arduino core 3.x, ESP32C3 Dev Module. BLE library is bundled with the ESP32 core. On first boot of this version choose Online (hold) or Offline (tap then hold). Settings at bottom of main menu allows Bluetooth setup, Offline mode, WiFi portal, Reset network, Back. Hold touch 3 seconds in setup to cancel to offline. Settings actions restart device. Open deployed HTTPS site in Android Chrome, Pair device > Set up with Bluetooth. Select Buddy, select or type 2.4 GHz SSID, enter password and Connect Buddy. The site sends its origin as server URL. For iPhone use WiFi portal and enter deployed URL manually. Existing backend is unchanged. BLE provisioning is a prototype without authenticated/encrypted GATT, and existing cloud API uses code-only pairing and insecure TLS in firmware; do not deploy commercially until secured. WiFi connected does not guarantee cloud reachable; verify website online status. No physical or Arduino compilation testing performed.

## WiFi setup by QR
See QR_SETUP.md. The QR is generated inside the firmware and scanned with the phone camera; no special ESP32 core or extra library is needed.
