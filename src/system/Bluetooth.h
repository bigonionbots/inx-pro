#pragma once



bool bluetoothEnabled();
bool setBluetoothEnabled(bool enabled);
bool bluetoothRunning();
/** True while startBluetooth()'s background start is still running. */
bool bluetoothStarting();
void startBluetooth();
void stopBluetooth();
