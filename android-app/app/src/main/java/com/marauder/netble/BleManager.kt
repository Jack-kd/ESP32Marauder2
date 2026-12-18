package com.marauder.netble

import android.Manifest
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothDevice
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCallback
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothManager
import android.bluetooth.BluetoothProfile
import android.content.Context
import android.content.pm.PackageManager
import android.os.Build
import androidx.core.content.ContextCompat
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import java.util.UUID

// GATT UUIDs must match LinkManager.cpp
object NetBleUuid {
    val SERVICE: UUID = UUID.fromString("ABAB0001-1234-5678-9ABC-DEF012345678")
    val CMD: UUID = UUID.fromString("ABAB0002-1234-5678-9ABC-DEF012345678")
    val RESP: UUID = UUID.fromString("ABAB0003-1234-5678-9ABC-DEF012345678")
    val STATUS: UUID = UUID.fromString("ABAB0004-1234-5678-9ABC-DEF012345678")
    val CCCD: UUID = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb")
}

data class ScanHit(val address: String, val name: String, val rssi: Int)

class BleManager(private val context: Context) {

    private val btManager = context.getSystemService(Context.BLUETOOTH_SERVICE) as BluetoothManager
    private val adapter: BluetoothAdapter? = btManager.adapter
    private var gatt: BluetoothGatt? = null
    private var cmdChar: BluetoothGattCharacteristic? = null
    private var respChar: BluetoothGattCharacteristic? = null
    private var connectedAddress: String? = null

    private val _scanResults = MutableStateFlow<List<ScanHit>>(emptyList())
    val scanResults: StateFlow<List<ScanHit>> = _scanResults

    private val _connectionState = MutableStateFlow<ConnState>(ConnState.Idle)
    val connectionState: StateFlow<ConnState> = _connectionState

    private val _messages = MutableStateFlow<List<String>>(emptyList())
    val messages: StateFlow<List<String>> = _messages

    private var cmdSeq = 0
    private val pendingWrite = java.util.LinkedList<ByteArray>()

    sealed interface ConnState {
        data object Idle : ConnState
        data object Scanning : ConnState
        data object Connecting : ConnState
        data class Connected(val address: String) : ConnState
        data class Error(val reason: String) : ConnState
    }

    fun hasPermissions(): Boolean {
        val needed = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            listOf(Manifest.permission.BLUETOOTH_SCAN, Manifest.permission.BLUETOOTH_CONNECT)
        } else {
            listOf(Manifest.permission.ACCESS_FINE_LOCATION)
        }
        return needed.all {
            ContextCompat.checkSelfPermission(context, it) == PackageManager.PERMISSION_GRANTED
        }
    }

    fun isBluetoothOn(): Boolean = adapter?.isEnabled == true

    private val scanCallback = object : android.bluetooth.le.ScanCallback() {
        override fun onScanResult(callbackType: Int, result: android.bluetooth.le.ScanResult) {
            val dev = result.device
            val name = try { dev.name } catch (e: SecurityException) { null } ?: return
            if (!name.startsWith("Marauder-", ignoreCase = true)) return
            val hit = ScanHit(dev.address, name, result.rssi)
            val cur = _scanResults.value.toMutableList()
            val idx = cur.indexOfFirst { it.address == hit.address }
            if (idx >= 0) cur[idx] = hit else cur.add(hit)
            _scanResults.value = cur
        }

        override fun onScanFailed(errorCode: Int) {
            _connectionState.value = ConnState.Error("BLE 扫描失败: $errorCode")
        }
    }

    fun startScan() {
        if (!hasPermissions()) {
            _connectionState.value = ConnState.Error("缺少蓝牙权限")
            return
        }
        val scanner = adapter?.bluetoothLeScanner ?: run {
            _connectionState.value = ConnState.Error("蓝牙不可用")
            return
        }
        _scanResults.value = emptyList()
        _connectionState.value = ConnState.Scanning
        scanner.startScan(scanCallback)
    }

    fun stopScan() {
        try { adapter?.bluetoothLeScanner?.stopScan(scanCallback) } catch (_: SecurityException) {}
    }

    fun connect(hit: ScanHit) {
        if (!hasPermissions()) {
            _connectionState.value = ConnState.Error("缺少蓝牙权限")
            return
        }
        stopScan()
        _connectionState.value = ConnState.Connecting
        val device: BluetoothDevice = try {
            adapter?.getRemoteDevice(hit.address) ?: return
        } catch (e: IllegalArgumentException) {
            _connectionState.value = ConnState.Error("地址无效")
            return
        }
        connectedAddress = hit.address
        gatt = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) {
            device.connectGatt(context, false, gattCallback, BluetoothDevice.TRANSPORT_LE)
        } else {
            device.connectGatt(context, false, gattCallback)
        }
    }

    private val gattCallback = object : BluetoothGattCallback() {
        override fun onConnectionStateChange(g: BluetoothGatt, status: Int, newState: Int) {
            if (status == BluetoothGatt.GATT_SUCCESS && newState == BluetoothProfile.STATE_CONNECTED) {
                _connectionState.value = ConnState.Connected(connectedAddress ?: "")
                g.requestMtu(517)
                g.discoverServices()
            } else if (newState == BluetoothProfile.STATE_DISCONNECTED) {
                _connectionState.value = ConnState.Error("连接断开")
                g.close()
                gatt = null
            }
        }

        override fun onMtuChanged(g: BluetoothGatt, mtu: Int, status: Int) {}

        override fun onServicesDiscovered(g: BluetoothGatt, status: Int) {
            if (status != BluetoothGatt.GATT_SUCCESS) {
                _connectionState.value = ConnState.Error("服务发现失败")
                return
            }
            val svc = g.getService(NetBleUuid.SERVICE)
            if (svc == null) {
                _connectionState.value = ConnState.Error("未找到 Marauder 服务")
                return
            }
            cmdChar = svc.getCharacteristic(NetBleUuid.CMD)
            respChar = svc.getCharacteristic(NetBleUuid.RESP)
            // Subscribe to notifications (API-version aware)
            respChar?.let { ch ->
                val props = ch.properties
                if (props and BluetoothGattCharacteristic.PROPERTY_NOTIFY != 0) {
                    val cccd = ch.getDescriptor(NetBleUuid.CCCD)
                    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                        g.setCharacteristicNotification(ch, true)
                        cccd?.let {
                            g.writeDescriptor(it, BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE)
                        }
                    } else {
                        @Suppress("DEPRECATION")
                        run {
                            g.setCharacteristicNotification(ch, true)
                            cccd?.let {
                                it.value = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE
                                g.writeDescriptor(it)
                            }
                        }
                    }
                }
            }
            appendMsg("已连接，服务就绪")
        }

        override fun onCharacteristicChanged(g: BluetoothGatt, value: ByteArray) {
            appendMsg(String(value, Charsets.UTF_8))
        }

        override fun onCharacteristicChanged(
            g: BluetoothGatt,
            characteristic: BluetoothGattCharacteristic,
            value: ByteArray
        ) {
            appendMsg(String(value, Charsets.UTF_8))
        }
    }

    private fun appendMsg(s: String) {
        val cur = _messages.value.toMutableList()
        cur.add(s)
        while (cur.size > 300) cur.removeAt(0)
        _messages.value = cur
    }

    fun sendCommand(cmd: String) {
        val ch = cmdChar ?: run { appendMsg("未连接"); return }
        val payload = "{\"id\":${++cmdSeq},\"cmd\":${quote(cmd)}}".toByteArray(Charsets.UTF_8)
        // Split into MTU-safe chunks (leave 3 bytes for ATT header). Effective MTU ~= 500.
        val mtu = gatt?.mtu ?: 23
        val chunkSize = (mtu - 3).coerceAtLeast(20).coerceAtMost(240)
        if (payload.size <= chunkSize) {
            writeChunk(ch, payload)
        } else {
            // For long commands, fragment with a trailing newline marker is not ideal;
            // CLI commands here are short, so just send first chunk (documented limit).
            writeChunk(ch, payload.copyOfRange(0, chunkSize))
            appendMsg("命令过长，已截断至 ${chunkSize} 字节")
        }
    }

    private fun quote(s: String): String {
        val b = StringBuilder("\"")
        for (c in s) {
            when (c) {
                '"' -> b.append("\\\"")
                '\\' -> b.append("\\\\")
                '\n' -> b.append("\\n")
                else -> b.append(c)
            }
        }
        b.append("\"")
        return b.toString()
    }

    private fun writeChunk(ch: BluetoothGattCharacteristic, bytes: ByteArray) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            gatt?.writeCharacteristic(ch, bytes, BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT)
        } else {
            @Suppress("DEPRECATION")
            run {
                ch.value = bytes
                gatt?.writeCharacteristic(ch)
            }
        }
    }

    fun disconnect() {
        gatt?.disconnect()
        gatt?.close()
        gatt = null
        _connectionState.value = ConnState.Idle
    }
}
