# Bluepad32 and BTstack, vendored (Metalio game mode: Bluetooth gamepads)

- Bluepad32 4.2.0 (https://github.com/ricardoquesada/bluepad32, tag `4.2.0`), Apache-2.0
  (`bluepad32/LICENSE`): `src/components/bluepad32` as `bluepad32/src`.
- BTstack at Bluepad32 4.2.0's submodule commit `5d4d8cc` (v1.6.2+,
  https://github.com/bluekitchen/btstack), BlueKitchen's BSD-style licence with a non-commercial
  clause (`btstack/LICENSE`): free for this open-source, non-commercial use; a commercial product
  would need a BlueKitchen licence. micro-ecc (BSD-2), rijndael (public domain) and the Bluedroid
  SBC/LC3/yxml/md5 headers (headers only) come with it under their own licences.

Built only by `env:metalio` (`lib_deps = inx-bluepad32=symlink://third_party/bluepad32`), and only
started by the game-mode boot. It needs the inx2 framework libs: a dual-mode controller whose
BR/EDR and standard VHCI start only after `esp_bt_controller_set_classic_host(true)`
(libbuilder `patches/inx-bt-classic-host.diff`).

## Kept

- Bluepad32: everything except the Pico/POSIX arch files, the USB console
  (`arch/uni_console_esp32.c`) and the Unijoysticle/NINA/MightyMiggy platforms with their GPIO and
  quadrature-mouse helpers. `include/bt/uni_bt_service.gatt.h` is generated from
  `bt/uni_bt_service.gatt` with BTstack's `tool/compile_gatt.py` (regenerate if the .gatt changes).
- BTstack: all headers of `src/`; the sources the gamepad host uses (`src/*.c` core, HCI/L2CAP,
  `classic/` HID host, SDP, link-key DBs, `ble/` SM/ATT/GATT client, `ble/gatt-service/` HIDS,
  battery, device information, scan parameters clients), `platform/freertos` run loop,
  `platform/embedded` hci_dump, `3rd-party/micro-ecc`, `3rd-party/rijndael`, and
  `port/esp32/btstack_port_esp32.c` + `btstack_tlv_esp32.c`.

## Changes (marked `Inx:`)

- `bluepad32/src/include/uni_config.h`, `bt/uni_bt_bredr.c`, `bt/uni_bt_sdp.c`: the ESP32-S31 is
  a dual-mode target too.
- `btstack/port/esp32/btstack_port_esp32.c`: asks the S31 controller for Classic before
  `esp_bt_controller_init()`; its HCI buffers are in PSRAM.

## Inx's own files (`inx/`)

- `btstack_config.h`: Classic + LE gamepad host, heap pools (`HAVE_MALLOC`), no audio or mesh.
- `inx_gamepad.h/.c`: Bluepad32 custom platform with a small C API (state, buttons) for the game.
- `bss_to_psram.py`: library extraScript; renames every object's `.bss` to `.ext_ram.bss.*` after
  compiling, so the stack's statics take PSRAM rather than internal RAM on every boot.
- `library.json` flags: Bluepad32's Kconfig values, and BTstack's micro-ecc renamed
  (`uECC_*` → `btstack_uECC_*`) since NimBLE's tinycrypt in the framework's libbt.a exports the same
  names.

## Updating

Copy the same files from a newer tag, re-apply the `Inx:` changes, regenerate the GATT header, and
build `env:metalio`.
