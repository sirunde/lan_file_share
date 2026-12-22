| Supported Targets | ESP32 | ESP32-C2 | ESP32-C3 | ESP32-C5 | ESP32-C6 | ESP32-C61 | ESP32-S2 | ESP32-S3 |
| ----------------- | ----- | -------- | -------- | -------- | -------- | --------- | -------- | -------- |

### Build and connect

The firmware requires a C++20-capable ESP-IDF toolchain. The component's CMake configuration enables C++20 automatically when you build with `idf.py build`.

On the ESP32, the LAN Share HTTP server listens on TCP port **10001**. From a device on the same LAN, open [http://192.168.1.50:10001/](http://192.168.1.50:10001/). If you change the ESP32's IP address, use the new address with the same port.

### Sharing files or text on the LAN

Open the LAN Share page and enter a device name. Choose a file (up to 100 MiB) and select **Upload file**, or paste text (up to 16 KiB in UTF-8) and select **Share text**. You only need to fill in the option you use. Keep the sending tab open until the item is received.

On the receiving device, select **Download** for a file or **View text**, then **Copy text**, for text. If the browser blocks clipboard access, use its Copy command on the selected text.
