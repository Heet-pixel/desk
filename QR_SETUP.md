# Buddy WiFi setup with QR code

## Why the old QR never showed
The old firmware tried to use "Add device" (Wi-Fi Easy Connect / DPP). The standard ESP32 Arduino core is built
without DPP, so the code printed "QR unavailable". This version does not depend on DPP: the QR generator is
built into the sketch and works on the standard core. Nothing extra to install.

## Flash
Arduino IDE -> board **ESP32C3 Dev Module**, **USB CDC On Boot: Enabled**, ESP32 Arduino core **3.x**.
Libraries: Adafruit SSD1306, Adafruit GFX, ArduinoJson v7. Open `Buddy_QR.ino` (or firmware/eyebuddy/eyebuddy.ino) and upload.

## Connect Buddy to WiFi
1. On Buddy choose **Online** (first start). A QR code appears on the OLED.
   Later: Menu -> Settings -> **QR WiFi setup**, or hold the touch sensor while plugging in power.
2. Open your phone's normal **Camera** app (or Google Lens) and scan it. Tap **Join** for the WiFi `Buddy-XXXXXX`.
   (Do NOT use Settings -> Wi-Fi -> Add device: that is a different protocol and will not work.)
3. The setup page opens by itself. If not, open http://192.168.4.1
4. Tap your 2.4 GHz network, enter the password, check the server address, tap **Connect Buddy**.
   Buddy tests the WiFi first. It only saves when the connection works, then restarts.
5. Buddy shows its 6-character pairing code. On the website tap **Pair device** and enter it.

## Tips
- Tap the touch sensor during setup to switch between the QR and written instructions. Hold 3 s to cancel.
- 2.4 GHz WiFi only. 5 GHz-only networks will not work.
- If the QR is hard to scan: hold the phone 10-20 cm away, steady, and avoid reflections. You can always join
  `Buddy-XXXXXX` manually in your phone's WiFi list and open 192.168.4.1.
- Backup: Settings -> Bluetooth setup, then use the Bluetooth option on the website (Android Chrome, HTTPS site).
- Server address: use the address of your hosted website (shown in the website's setup steps).
