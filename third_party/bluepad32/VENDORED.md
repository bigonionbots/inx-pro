# Bluepad32 and BTstack, vendored (Metalio game mode: Bluetooth gamepads)

- Bluepad32 4.2.0 (https://github.com/ricardoquesada/bluepad32, tag `4.2.0`), Apache-2.0
  (`bluepad32/LICENSE`): `src/components/bluepad32` as `bluepad32/src`.
- BTstack at Bluepad32 4.2.0's submodule commit `5d4d8cc` (v1.6.2+,
  https://github.com/bluekitchen/btstack), BlueKitchen's BSD-style licence with a non-commercial
  clause (`btstack/LICENSE`): free for this open-source, non-commercial use; a commercial product
  would need a BlueKitchen licence. micro-ecc (BSD-2), rijndael (public domain) and the Bluedroid
  SBC/LC3/yxml/md5 headers (headers only) come with it under their own licences.

Built only by `env:metalio` (`lib_deps = inx-bluepad32=symlink://third_party/bluepad32`), and only
started by the game-mode boot. It needs the inx framework libs (inx6 now): a dual-mode controller
whose BR/EDR and standard VHCI start only after `esp_bt_controller_set_classic_host(true)`
(libbuilder `patches/inx-bt-classic-host.diff`), esp32s31-bt-lib cc027ec with IDF 911ae26bd1 and
2bd03ecc66 backported (the LP clock on the main XTAL: Classic heard nothing on the RC clock), and
`CONFIG_BT_CTRL_ALLOW_MALLOC_FROM_SPIRAM=y` (the controller's start then takes ~45 KB of internal
RAM, not ~80 KB).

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
  `esp_bt_controller_init()`; its HCI buffers are in PSRAM; the LE side gets 1 connection and
  4 ACL buffers (game mode turns LE gamepads on: `inx_gamepad_set_le()`); internal RAM is logged at each step of the controller's start.
- `bluepad32/src/bt/uni_bt_setup.c`: on the S31 the HCI event filters are cleared rather than set to
  "inquiry results from peripherals only": the controller's inquiry filter is off
  (`inq_filter_en = 0`), and with the filter set it reported no inquiry results at all.

## Inx's own files (`inx/`)

- `btstack_config.h`: Classic + LE gamepad host, heap pools (`HAVE_MALLOC`), no audio or mesh, no
  controller-to-host flow control (the S31 controller rejects Host Buffer Size).
- `inx_gamepad.h/.c`: Bluepad32 custom platform with a small C API (state, buttons) for the game.
  It skips what is not a peripheral (no inquiry filter, above), pauses inquiry while a found pad
  connects, and runs security level 0 (no pairing or encryption): the S31's BR/EDR controller
  accepts Set Connection Encryption after pairing but never reports Encryption Change, so an
  encrypted HID channel never opens. The abxylute M4 (HID mode) connects without encryption.
- `bss_to_psram.py`: library extraScript; renames every object's `.bss` to `.ext_ram.bss.*` after
  compiling, so the stack's statics take PSRAM rather than internal RAM on every boot.
- `library.json` flags: Bluepad32's Kconfig values, and BTstack's micro-ecc renamed
  (`uECC_*` → `btstack_uECC_*`) since NimBLE's tinycrypt in the framework's libbt.a exports the same
  names.

## Updating

Copy the same files from a newer tag, re-apply the `Inx:` changes, regenerate the GATT header, and
build `env:metalio`.
