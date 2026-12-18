package com.marauder.netble

import android.Manifest
import android.os.Build
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.input.TextFieldValue
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import org.json.JSONObject

class MainActivity : ComponentActivity() {

    private lateinit var ble: BleManager

    private val requestPerms = registerForActivityResult(
        ActivityResultContracts.RequestMultiplePermissions()
    ) { /* result handled by state flows on next action */ }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        ble = BleManager(this)
        requestRuntimePermissions()

        setContent {
            MaterialTheme(colorScheme = darkColorScheme()) {
                Surface(modifier = Modifier.fillMaxSize(), color = Color(0xFF0B1020)) {
                    AppScreen(ble)
                }
            }
        }
    }

    private fun requestRuntimePermissions() {
        val perms = mutableListOf<String>()
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            perms += listOf(
                Manifest.permission.BLUETOOTH_SCAN,
                Manifest.permission.BLUETOOTH_CONNECT,
                Manifest.permission.BLUETOOTH_ADVERTISE
            )
        } else {
            perms += Manifest.permission.ACCESS_FINE_LOCATION
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            perms += Manifest.permission.POST_NOTIFICATIONS
        }
        requestPerms.launch(perms.toTypedArray())
    }

    override fun onDestroy() {
        ble.disconnect()
        super.onDestroy()
    }
}

@Composable
fun AppScreen(ble: BleManager) {
    val connState by ble.connectionState.collectAsState()
    var tab by remember { mutableIntStateOf(0) }

    Column(modifier = Modifier.fillMaxSize().padding(12.dp)) {
        // Header
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text("Marauder NetBLE", color = Color(0xFF8AB4FF), fontSize = 20.sp)
            Spacer(Modifier.weight(1f))
            StatusPill(connState)
        }
        Spacer(Modifier.height(8.dp))

        when (connState) {
            is BleManager.ConnState.Connected -> {
                TabRow(selectedTabIndex = tab, containerColor = Color(0xFF151D38)) {
                    Tab(selected = tab == 0, onClick = { tab = 0 }, text = { Text("控制") })
                    Tab(selected = tab == 1, onClick = { tab = 1 }, text = { Text("目标") })
                    Tab(selected = tab == 2, onClick = { tab = 2 }, text = { Text("日志") })
                }
                Spacer(Modifier.height(8.dp))
                when (tab) {
                    0 -> ControlTab(ble)
                    1 -> TargetsTab(ble)
                    2 -> LogTab(ble)
                }
            }
            else -> ConnectTab(ble, connState)
        }
    }
}

@Composable
fun StatusPill(state: BleManager.ConnState) {
    val (text, color) = when (state) {
        is BleManager.ConnState.Connected -> "已连接" to Color(0xFF4CAF50)
        is BleManager.ConnState.Connecting -> "连接中" to Color(0xFFFF9800)
        is BleManager.ConnState.Scanning -> "扫描中" to Color(0xFF2196F3)
        is BleManager.ConnState.Error -> "未连接" to Color(0xFFF44336)
        is BleManager.ConnState.Idle -> "未连接" to Color(0xFF9E9E9E)
    }
    Box(
        modifier = Modifier
            .background(color.copy(alpha = 0.2f), RoundedCornerShape(12.dp))
            .border(1.dp, color, RoundedCornerShape(12.dp))
            .padding(horizontal = 10.dp, vertical = 4.dp)
    ) { Text(text, color = color, fontSize = 12.sp) }
}

@Composable
fun ConnectTab(ble: BleManager, state: BleManager.ConnState) {
    val results by ble.scanResults.collectAsState()

    Column(modifier = Modifier.fillMaxSize()) {
        Button(
            onClick = { ble.startScan() },
            modifier = Modifier.fillMaxWidth(),
            colors = ButtonDefaults.buttonColors(containerColor = Color(0xFF3B7CFF))
        ) {
            Icon(Icons.Filled.Bluetooth, null)
            Spacer(Modifier.width(8.dp))
            Text(if (state is BleManager.ConnState.Scanning) "扫描中…" else "扫描 Marauder 设备")
        }
        if (state is BleManager.ConnState.Error) {
            Text((state as BleManager.ConnState.Error).reason, color = Color(0xFFFF8A80), fontSize = 12.sp)
        }
        Spacer(Modifier.height(12.dp))
        Text("附近设备（点击连接）：", color = Color(0xFF93A4CC), fontSize = 13.sp)
        Spacer(Modifier.height(6.dp))
        LazyColumn(verticalArrangement = Arrangement.spacedBy(8.dp)) {
            items(results) { hit ->
                Card(
                    modifier = Modifier.fillMaxWidth().clickable { ble.connect(hit) },
                    colors = CardDefaults.cardColors(containerColor = Color(0xFF151D38))
                ) {
                    Row(Modifier.padding(14.dp), verticalAlignment = Alignment.CenterVertically) {
                        Icon(Icons.Filled.Router, null, tint = Color(0xFF8AB4FF))
                        Spacer(Modifier.width(12.dp))
                        Column(Modifier.weight(1f)) {
                            Text(hit.name, color = Color.White, fontSize = 15.sp)
                            Text(hit.address, color = Color(0xFF6B7BA8), fontSize = 11.sp,
                                fontFamily = FontFamily.Monospace)
                        }
                        Text("${hit.rssi} dBm", color = Color(0xFF4CAF50), fontSize = 12.sp)
                    }
                }
            }
        }
        if (results.isEmpty() && state !is BleManager.ConnState.Scanning) {
            Box(Modifier.fillMaxSize(), contentAlignment = Alignment.Center) {
                Text("板子通电后点击上方扫描\n设备名以 Maraude- 开头", color = Color(0xFF6B7BA8),
                    fontSize = 14.sp, textAlign = androidx.compose.ui.text.style.TextAlign.Center)
            }
        }
    }
}

val QUICK_COMMANDS = listOf(
    "scan" to "扫描AP", "stopscan" to "停止", "scan -c 6" to "扫信道6",
    "attack -t deauth" to "取消认证", "attack -t beacon" to "信标洪水",
    "ble_scan" to "蓝牙扫描", "status" to "状态", "settings" to "设置",
    "help" to "帮助", "clearlist" to "清空列表"
)

@Composable
fun ControlTab(ble: BleManager) {
    var cmdText by remember { mutableStateOf(TextFieldValue("scan")) }

    Column(modifier = Modifier.fillMaxSize()) {
        Card(colors = CardDefaults.cardColors(containerColor = Color(0xFF151D38)),
            modifier = Modifier.fillMaxWidth()) {
            Row(Modifier.padding(10.dp), verticalAlignment = Alignment.CenterVertically) {
                OutlinedTextField(
                    value = cmdText, onValueChange = { cmdText = it },
                    label = { Text("Marauder 命令") }, singleLine = true,
                    modifier = Modifier.weight(1f)
                )
                Spacer(Modifier.width(8.dp))
                Button(onClick = { ble.sendCommand(cmdText.text) }) { Text("发送") }
            }
        }
        Spacer(Modifier.height(10.dp))
        Text("快捷命令", color = Color(0xFF93A4CC), fontSize = 13.sp)
        Spacer(Modifier.height(6.dp))
        val chunks = QUICK_COMMANDS.chunked(2)
        Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
            chunks.forEach { pair ->
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp), modifier = Modifier.fillMaxWidth()) {
                    pair.forEach { (cmd, label) ->
                        Button(
                            onClick = { cmdText = TextFieldValue(cmd); ble.sendCommand(cmd) },
                            modifier = Modifier.weight(1f),
                            colors = ButtonDefaults.buttonColors(containerColor = Color(0xFF24315C))
                        ) { Text(label, fontSize = 13.sp) }
                    }
                }
            }
        }
        Spacer(Modifier.height(10.dp))
        Row {
            Button(onClick = { ble.disconnect() }, colors = ButtonDefaults.buttonColors(containerColor = Color(0xFF7A2A2A))) {
                Icon(Icons.Filled.LinkOff, null); Spacer(Modifier.width(6.dp)); Text("断开")
            }
        }
    }
}

@Composable
fun TargetsTab(ble: BleManager) {
    val messages by ble.messages.collectAsState()
    // Extract AP list from the last "aplist" JSON message
    var apLines by remember { mutableStateOf<List<String>>(emptyList()) }
    LaunchedEffect(messages) {
        val found = mutableListOf<String>()
        messages.asReversed().forEach { msg ->
            try {
                val o = JSONObject(msg)
                if (o.optString("type") == "aplist") {
                    val arr = o.getJSONArray("aps")
                    for (i in 0 until arr.length()) {
                        val ap = arr.getJSONObject(i)
                        found += "${ap.getInt("ch")}ch  ${ap.getInt("rssi")}dBm  ${ap.getString("ssid")}"
                    }
                    return@forEach
                }
            } catch (_: Exception) {}
        }
        apLines = found
    }
    Column(modifier = Modifier.fillMaxSize()) {
        Button(onClick = { ble.sendCommand("scan") }, modifier = Modifier.fillMaxWidth()) { Text("重新扫描 AP") }
        Spacer(Modifier.height(8.dp))
        if (apLines.isEmpty()) {
            Text("切换到“控制”页发送 scan，结果会显示在这里。", color = Color(0xFF6B7BA8), fontSize = 13.sp)
        } else {
            LazyColumn(verticalArrangement = Arrangement.spacedBy(4.dp)) {
                items(apLines) { line ->
                    Text(line, color = Color(0xFFC8D6F5), fontSize = 13.sp,
                        fontFamily = FontFamily.Monospace,
                        modifier = Modifier.background(Color(0xFF151D38), RoundedCornerShape(6.dp)).padding(8.dp).fillMaxWidth())
                }
            }
        }
    }
}

@Composable
fun LogTab(ble: BleManager) {
    val messages by ble.messages.collectAsState()
    LazyColumn(modifier = Modifier.fillMaxSize(), reverseLayout = false) {
        items(messages.takeLast(200)) { msg ->
            Text(msg, color = Color(0xFF9FE08A), fontSize = 11.sp,
                fontFamily = FontFamily.Monospace,
                modifier = Modifier.fillMaxWidth().padding(vertical = 2.dp))
        }
    }
}
