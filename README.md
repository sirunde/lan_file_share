| Supported Targets | ESP32 | ESP32-C2 | ESP32-C3 | ESP32-C5 | ESP32-C6 | ESP32-C61 | ESP32-S2 | ESP32-S3 |
| ----------------- | ----- | -------- | -------- | -------- | -------- | --------- | -------- | -------- |

### Build and connect

#### ESP32

The firmware requires a C++20-capable ESP-IDF toolchain. The component's CMake configuration enables C++20 automatically when you build with `idf.py build`.

On the ESP32, the LAN Share HTTP server listens on TCP port **10001**. From a device on the same LAN, open [http://192.168.1.50:10001/](http://192.168.1.50:10001/). If you change the ESP32's IP address, use the new address with the same port.

#### Linux or windows

From the project root, build and run the standalone server with a C++20-capable GCC:

```bash
cd main
g++ -std=c++20 -pthread pp.cpp -o lan-share
./lan-share
```

Run the server from `main` so it can find `share.html`. Open [http://localhost:10001/](http://localhost:10001/) on the Linux host, or use the Linux host's LAN IP address with port **10001** from another device.

### Sharing files or text on the LAN

![LAN Share page showing file upload and text sharing options](lan-share.png)

Open the LAN Share page and enter a device name. Choose a file (up to 100 MiB) and select **Upload file**, or paste text (up to 16 KiB in UTF-8) and select **Share text**. You only need to fill in the option you use. Keep the sending tab open until the item is received.

On the receiving device, select **Download** for a file or **View text**, then **Copy text**, for text. If the browser blocks clipboard access, use its Copy command on the selected text.
