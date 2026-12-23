# Webserver Endpoints

This document describes all HTTP and WebSocket endpoints available on the Inx Reader webserver.

- [Webserver Endpoints](#webserver-endpoints)
  - [Overview](#overview)
  - [HTTP Endpoints](#http-endpoints)
    - [GET `/` - Home Page](#get----home-page)
    - [GET `/files` - File Browser Page](#get-files---file-browser-page)
    - [GET `/settings` - Settings Page](#get-settings---settings-page)
    - [GET `/games` - Game Box Art (Metalio)](#get-games---game-box-art-metalio)
    - [GET `/api/status` - Device Status](#get-apistatus---device-status)
    - [GET `/api/settings` - Device Settings](#get-apisettings---device-settings)
    - [POST `/api/settings` - Update Device Settings](#post-apisettings---update-device-settings)
    - [GET `/api/files` - List Files](#get-apifiles---list-files)
    - [POST `/upload` - Upload File](#post-upload---upload-file)
    - [POST `/mkdir` - Create Folder](#post-mkdir---create-folder)
    - [POST `/delete` - Delete File or Folder](#post-delete---delete-file-or-folder)
  - [WebSocket Endpoint](#websocket-endpoint)
    - [Port 81 - Fast Binary Upload](#port-81---fast-binary-upload)
  - [Network Modes](#network-modes)
    - [Station Mode (STA)](#station-mode-sta)
    - [Access Point Mode (AP)](#access-point-mode-ap)
  - [Notes](#notes)


## Overview

The Inx Reader exposes a webserver for file management and device monitoring:

- **HTTP Server**: Port 80
- **WebSocket Server**: Port 81 (for fast binary uploads)

---

## HTTP Endpoints

### GET `/` - Home Page

Serves the home page HTML interface.

**Request:**
```bash
curl http://xteink.local/
```

**Response:** HTML page (200 OK)

---

### GET `/files` - File Browser Page

Serves the file browser HTML interface.

**Request:**
```bash
curl http://xteink.local/files
```

**Response:** HTML page (200 OK)

---

### GET `/settings` - Settings Page

Serves the browser-based device settings interface.

**Request:**
```bash
curl http://xteink.local/settings
```

**Response:** HTML page (200 OK)

---

### GET `/games` - Game Box Art (Metalio)

Serves a page that fetches box art for the `.gb`/`.gbc` ROMs in `/Games`. The browser does the
internet work: it lists `/Games` through `/api/files`, gets the box art names from the
[libretro thumbnails](https://github.com/libretro-thumbnails) repositories on GitHub (cached in the
browser for a week), matches each ROM by name (GoodTools and No-Intro tags), downloads the art,
fits it into 215 x 200 grey on white, and saves it next to the ROM as `<ROM name>.png` through
`/upload`. The game menu shows these pictures in its grid. Only on the Metalio E-INK4 Plus.

**Response:** HTML page (200 OK)

---

### GET `/api/status` - Device Status

Returns JSON with device status information.

**Request:**
```bash
curl http://xteink.local/api/status
```

**Response (200 OK):**
```json
{
  "version": "1.0.0",
  "ip": "192.168.1.100",
  "mode": "STA",
  "rssi": -45,
  "freeHeap": 123456,
  "uptime": 3600
}
```

| Field      | Type   | Description                                               |
| ---------- | ------ | --------------------------------------------------------- |
| `version`  | string | Inx firmware version                               |
| `ip`       | string | Device IP address                                         |
| `mode`     | string | `"STA"` (connected to WiFi) or `"AP"` (access point mode) |
| `rssi`     | number | WiFi signal strength in dBm (0 in AP mode)                |
| `freeHeap` | number | Free heap memory in bytes                                 |
| `uptime`   | number | Seconds since device boot                                 |

---

### GET `/api/recent-listened` - Recently Listened Audiobooks

The audiobooks listened to recently, with the listening figures, for the home page's Recently
Listened panel. Builds without the audio module (`INX_HAS_AUDIO_MODULE`) answer
`{"available": false}`.

**Request:**
```bash
curl http://xteink.local/api/recent-listened
```

**Response (200 OK):**
```json
{
  "available": true,
  "stats": {
    "todaySeconds": 1260,
    "weekSeconds": 15840,
    "totalSeconds": 412300,
    "finished": 3,
    "streak": 5
  },
  "books": [
    {
      "title": "The Eye of the Bedlam Bride",
      "author": "Matt Dinniman",
      "positionMs": 34953000,
      "durationMs": 81240000,
      "progress": 0.4302,
      "source": "card",
      "path": "/audiobooks/The Eye of the Bedlam Bride",
      "itemId": "2a0a2cda-9078-4936-929c-ec95646cf471",
      "coverUrl": "/download?path=/.system/cache/abs-covers/2a0a2cda-9078-4936-929c-ec95646cf471.jpg&inline=1"
    }
  ]
}
```

| Field                | Type           | Description                                                            |
| -------------------- | -------------- | ---------------------------------------------------------------------- |
| `stats.*Seconds`     | number         | Listening today, in the last 7 days, and in all, on this device        |
| `stats.finished`     | number         | Audiobooks listened to the end                                         |
| `stats.streak`       | number         | Days in a row with listening, up to today (or yesterday)               |
| `books[].progress`   | number or null | Position in the whole book, 0 to 1 (null when the duration is unknown) |
| `books[].source`     | string         | `"card"` (a file or folder on the SD card) or `"audiobookshelf"` (streamed) |
| `books[].itemId`     | string         | The Audiobookshelf item, for downloaded and streamed books             |
| `books[].coverUrl`   | string or null | The cover image, served by `/download`                                 |

---

### GET and POST `/api/transcription`

GET returns the current voice transcription settings. POST replaces the settings on the SD card.
Send JSON such as `{"provider":"ollama","server":"http://192.168.1.10:11434","model":"gemma4:e2b"}`.
Use the base URL without a path. The reader appends `/v1/audio/transcriptions` and sends the WAV
as multipart form data with fields `file` and `model` when the user requests transcription.
Send `{"provider":"gemini"}` to select Gemini. Invalid settings return HTTP 400.

GET `/api/gemini` reports key status and the last four characters. POST `{"apiKey":"..."}`
to that endpoint to set the key, or use DELETE to remove it. These requests leave provider
selection unchanged.

### GET `/api/settings` - Device Settings

Returns the current web-editable device settings.

**Request:**
```bash
curl http://xteink.local/api/settings
```

**OPDS fields in the response:**

| Field             | Type    | Description                                      |
| ----------------- | ------- | ------------------------------------------------ |
| `opdsServerUrl`   | string  | OPDS catalog URL                                 |
| `opdsUsername`    | string  | OPDS HTTP Basic auth username                    |
| `opdsPasswordSet` | boolean | `true` when an OPDS password is saved            |

**Security note:** `opdsPassword` is never returned by `GET /api/settings`.

---

### POST `/api/settings` - Update Device Settings

Updates one or more settings. Send only the fields to change.

**Request:**
```bash
curl -X POST http://xteink.local/api/settings \
  -H "Content-Type: application/json" \
  -d '{"opdsServerUrl":"http://server:8080/opds","opdsUsername":"reader"}'
```

**OPDS request fields:**

| Field           | Type   | Description                                      |
| --------------- | ------ | ------------------------------------------------ |
| `opdsServerUrl` | string | OPDS catalog URL, up to 127 characters           |
| `opdsUsername`  | string | OPDS username, up to 63 characters               |
| `opdsPassword`  | string | OPDS password, up to 63 characters               |

If `opdsPassword` is omitted, the saved password is preserved. If `opdsPassword` is present and empty, the saved password is cleared.

**Response (200 OK):**
```json
{"status":"ok"}
```

---

### GET `/api/files` - List Files

Returns a JSON array of files and folders in the specified directory.

**Request:**
```bash
# List root directory
curl http://xteink.local/api/files

# List specific directory
curl "http://xteink.local/api/files?path=/Books"
```

**Query Parameters:**

| Parameter | Required | Default | Description            |
| --------- | -------- | ------- | ---------------------- |
| `path`    | No       | `/`     | Directory path to list |

**Response (200 OK):**
```json
[
  {"name": "MyBook.epub", "size": 1234567, "isDirectory": false, "isEpub": true},
  {"name": "Notes", "size": 0, "isDirectory": true, "isEpub": false},
  {"name": "document.pdf", "size": 54321, "isDirectory": false, "isEpub": false}
]
```

| Field         | Type    | Description                              |
| ------------- | ------- | ---------------------------------------- |
| `name`        | string  | File or folder name                      |
| `size`        | number  | Size in bytes (0 for directories)        |
| `isDirectory` | boolean | `true` if the item is a folder           |
| `isEpub`      | boolean | `true` if the file has `.epub` extension |

**Notes:**
- Hidden files (starting with `.`) are automatically filtered out
- System folders (`System Volume Information`, `.metadata`) are hidden

---

### POST `/upload` - Upload File

Uploads a file to the SD card via multipart form data.

**Request:**
```bash
# Upload to root directory
curl -X POST -F "file=@mybook.epub" http://xteink.local/upload

# Upload to specific directory
curl -X POST -F "file=@mybook.epub" "http://xteink.local/upload?path=/Books"
```

**Query Parameters:**

| Parameter | Required | Default | Description                     |
| --------- | -------- | ------- | ------------------------------- |
| `path`    | No       | `/`     | Target directory for the upload |

**Response (200 OK):**
```
File uploaded successfully: mybook.epub
```

**Error Responses:**

| Status | Body                                            | Cause                       |
| ------ | ----------------------------------------------- | --------------------------- |
| 400    | `Failed to create file on SD card`              | Cannot create file          |
| 400    | `Failed to write to SD card - disk may be full` | Write error during upload   |
| 400    | `Failed to write final data to SD card`         | Error flushing final buffer |
| 400    | `Upload aborted`                                | Client aborted the upload   |
| 400    | `Unknown error during upload`                   | Unspecified error           |

**Notes:**
- Existing files with the same name will be overwritten
- Uses a 4KB buffer for efficient SD card writes

---

### POST `/mkdir` - Create Folder

Creates a new folder on the SD card.

**Request:**
```bash
curl -X POST -d "name=NewFolder&path=/" http://xteink.local/mkdir
```

**Form Parameters:**

| Parameter | Required | Default | Description                  |
| --------- | -------- | ------- | ---------------------------- |
| `name`    | Yes      | -       | Name of the folder to create |
| `path`    | No       | `/`     | Parent directory path        |

**Response (200 OK):**
```
Folder created: NewFolder
```

**Error Responses:**

| Status | Body                          | Cause                         |
| ------ | ----------------------------- | ----------------------------- |
| 400    | `Missing folder name`         | `name` parameter not provided |
| 400    | `Folder name cannot be empty` | Empty folder name             |
| 400    | `Folder already exists`       | Folder with same name exists  |
| 500    | `Failed to create folder`     | SD card error                 |

---

### POST `/delete` - Delete File or Folder

Deletes a file or folder from the SD card.

**Request:**
```bash
# Delete a file
curl -X POST -d "path=/Books/mybook.epub&type=file" http://xteink.local/delete

# Delete an empty folder
curl -X POST -d "path=/OldFolder&type=folder" http://xteink.local/delete
```

**Form Parameters:**

| Parameter | Required | Default | Description                      |
| --------- | -------- | ------- | -------------------------------- |
| `path`    | Yes      | -       | Path to the item to delete       |
| `type`    | No       | `file`  | Type of item: `file` or `folder` |

**Response (200 OK):**
```
Deleted successfully
```

**Error Responses:**

| Status | Body                                          | Cause                         |
| ------ | --------------------------------------------- | ----------------------------- |
| 400    | `Missing path`                                | `path` parameter not provided |
| 400    | `Cannot delete root directory`                | Attempted to delete `/`       |
| 400    | `Folder is not empty. Delete contents first.` | Non-empty folder              |
| 403    | `Cannot delete system files`                  | Hidden file (starts with `.`) |
| 403    | `Cannot delete protected items`               | Protected system folder       |
| 404    | `Item not found`                              | Path does not exist           |
| 500    | `Failed to delete item`                       | SD card error                 |

**Protected Items:**
- Files/folders starting with `.`
- `System Volume Information`
- `.metadata`

---

## WebSocket Endpoint

### Port 81 - Fast Binary Upload

A WebSocket endpoint for high-speed binary file uploads. More efficient than HTTP multipart for large files.

**Connection:**
```
ws://xteink.local:81/
```

**Protocol:**

1. **Client** sends TEXT message: `START:<filename>:<size>:<path>`
2. **Server** responds with TEXT: `READY`
3. **Client** sends BINARY messages with file data chunks
4. **Server** sends TEXT progress updates: `PROGRESS:<received>:<total>`
5. **Server** sends TEXT when complete: `DONE` or `ERROR:<message>`

**Example Session:**

```
Client -> "START:mybook.epub:1234567:/Books"
Server -> "READY"
Client -> [binary chunk 1]
Client -> [binary chunk 2]
Server -> "PROGRESS:65536:1234567"
Client -> [binary chunk 3]
...
Server -> "PROGRESS:1234567:1234567"
Server -> "DONE"
```

**Error Messages:**

| Message                           | Cause                              |
| --------------------------------- | ---------------------------------- |
| `ERROR:Failed to create file`     | Cannot create file on SD card      |
| `ERROR:Invalid START format`      | Malformed START message            |
| `ERROR:No upload in progress`     | Binary data received without START |
| `ERROR:Write failed - disk full?` | SD card write error                |

**Example with `websocat`:**
```bash
# Interactive session
websocat ws://xteink.local:81

# Then type:
START:mybook.epub:1234567:/Books
# Wait for READY, then send binary data
```

**Notes:**
- Progress updates are sent every 64KB or at completion
- Disconnection during upload will delete the incomplete file
- Existing files with the same name will be overwritten

---

## Network Modes

The device can operate in two network modes:

### Station Mode (STA)
- Device connects to an existing WiFi network
- IP address assigned by router/DHCP
- `mode` field in `/api/status` returns `"STA"`
- `rssi` field shows signal strength

### Access Point Mode (AP)
- Device creates its own WiFi hotspot
- Default IP is typically `192.168.4.1`
- `mode` field in `/api/status` returns `"AP"`
- `rssi` field returns `0`

---

## Notes

- These examples use `xteink.local`. If your network does not support mDNS or the address does not resolve, replace it with the specific **IP Address** displayed on your device screen (e.g., `http://192.168.1.102/`).
- All paths on the SD card start with `/`
- Trailing slashes are automatically stripped (except for root `/`)
- The webserver uses chunked transfer encoding for file listings

## Local Endpoint Testing

For quick API checks without flashing a device, run the dashboard-only simulator:

```bash
CROSSPOINT_SIM_SD=./fs_ pio run -e simulator_web -t run_simulator
```

After the simulated device starts a hotspot or local network server, replace `http://xteink.local` in the examples above with `http://127.0.0.1:8080`.

For full SDL/device UI simulator setup, see the [README](../README.md#simulator) and the [CrossPoint simulator project](https://github.com/crosspoint-reader/crosspoint-simulator).
