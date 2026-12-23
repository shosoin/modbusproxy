// ====================================================================
// DIAGNÓSTICO Y EMULACIÓN
//
// 1. VIGILANCIA DE CLIENTE (modo debug, cfg.watchOn / cfg.watchIP)
//    Registra TODAS las peticiones de una IP (p.ej. un cargador V2C) para
//    hacer ingeniería inversa de qué registros pide y detectar si cambia:
//      - Catálogo: una fila por cada (Unit ID, función, registro, cantidad)
//        distinta, con contadores, primera/última vez y últimos datos.
//        Ocupa poco y cubre todo el tiempo desde el arranque o el borrado.
//      - Últimas MAX_WATCH_LOG peticiones de esa IP (buffer circular).
//    Solo en RAM: se pierde al reiniciar. Descarga en /watch.csv.
//
// 2. v2c-huawei-dongle-emulator (cfg.emuOn)
//    El V2C en modo "Huawei dongle" lee la potencia de red del contador en
//    el registro 37113 (I32, W, + = exportación a red) del inversor. Si el
//    contador está conectado a un EMMA, el inversor no tiene ese registro y
//    responde excepción 0x03. Con el emulador activo, el proxy NO reenvía
//    esa petición: lee del EMMA (cfg.emuSrcUnit / cfg.emuSrcReg, I32, W),
//    invierte el signo si cfg.emuInvert y responde al cliente con su propio
//    Transaction ID y Unit ID, como si contestara el inversor.
//    Por defecto: EMMA Unit ID 0, registro 31657 (contador integrado del
//    EMMA, + = importación, según evcc) con signo invertido.
//    Se aplica a cualquier cliente y Unit ID; el resto del tráfico pasa
//    tal cual.
// ====================================================================
#pragma once

// ---------------------------- EMULADOR ------------------------------
const uint8_t  EMU_FC        = 0x03;
const uint16_t EMU_REG       = 37113;   // Huawei: power meter active power
const uint16_t EMU_REG_COUNT = 2;

// ¿La petición (MBAP + PDU) es la que emula el proxy?
bool emuMatches(const uint8_t* pdu, uint16_t pduLen) {
    if (!cfg.emuOn || pduLen != 5) return false;
    uint16_t reg = ((uint16_t)pdu[1] << 8) | pdu[2];
    uint16_t cnt = ((uint16_t)pdu[3] << 8) | pdu[4];
    return pdu[0] == EMU_FC && reg == EMU_REG && cnt == EMU_REG_COUNT;
}

// Atiende la petición emulada. Llamar con backendMutex tomado y
// backendClient conectado. Rellena tx (respuesta, excepción, datos).
void emuServe(WiFiClient& cli, const uint8_t* mbap, ModbusTransaction& tx) {
    tx.emulated = true;

    // Petición al EMMA: mismo Transaction ID que el cliente
    const uint8_t q[12] = { mbap[0], mbap[1], 0x00, 0x00, 0x00, 0x06, cfg.emuSrcUnit, 0x03,
                            (uint8_t)(cfg.emuSrcReg >> 8), (uint8_t)(cfg.emuSrcReg & 0xFF), 0x00, 0x02 };
    backendClient.write(q, 12);

    uint8_t rm[7];
    uint8_t rp[260];
    uint16_t rpLen = 0;
    bool got = false;
    if (readExact(backendClient, rm, 7, 1000)) {
        uint16_t remLen = ((uint16_t)rm[4] << 8) | rm[5];
        if (remLen >= 2 && remLen < 260) {
            rpLen = remLen - 1;
            got = readExact(backendClient, rp, rpLen, 1000);
        }
    }
    if (!got) {
        // Mismo tratamiento que el reenvío normal: sin respuesta al cliente
        tx.responseOk = false;
        backendClient.stop();
        currentBackendState = BK_STANDBY;
        return;
    }
    tx.responseOk = true;

    uint8_t out[13];
    uint16_t outLen;
    out[0] = mbap[0]; out[1] = mbap[1];   // Transaction ID del cliente
    out[2] = mbap[2]; out[3] = mbap[3];   // Protocol ID
    out[6] = mbap[6];                     // Unit ID que pidió el cliente

    if (rpLen >= 6 && rp[0] == 0x03 && rp[1] == 4) {
        int32_t v = (int32_t)(((uint32_t)rp[2] << 24) | ((uint32_t)rp[3] << 16) |
                              ((uint32_t)rp[4] << 8)  |  (uint32_t)rp[5]);
        // 0x7FFFFFFF / 0x80000000 = "sin dato" en Huawei: no se toca
        if (cfg.emuInvert && v != INT32_MAX && v != INT32_MIN) v = -v;
        out[4] = 0x00; out[5] = 0x07;
        out[7] = 0x03; out[8] = 0x04;
        out[9]  = (uint8_t)((uint32_t)v >> 24);
        out[10] = (uint8_t)((uint32_t)v >> 16);
        out[11] = (uint8_t)((uint32_t)v >> 8);
        out[12] = (uint8_t)v;
        outLen = 13;
        tx.resDataLen = 4;
        memcpy(tx.resData, out + 9, 4);
    } else {
        // Excepción del EMMA (se reenvía su código) o respuesta inesperada (0x04)
        uint8_t exc = (rpLen >= 2 && (rp[0] & 0x80)) ? rp[1] : 0x04;
        out[4] = 0x00; out[5] = 0x03;
        out[7] = EMU_FC | 0x80; out[8] = exc;
        outLen = 9;
        tx.errorCode = exc;
    }
    cli.write(out, outLen);
    bytesToHexStr(out, outLen, tx.resHex, sizeof(tx.resHex));
}

// ----------------------- VIGILANCIA DE CLIENTE ----------------------
enum WatchStatus : uint8_t { WS_OK, WS_EXC, WS_NO_RESP, WS_MALFORMED };

struct WatchReg {
    uint8_t  unit, fc;
    uint16_t reg, cnt;
    uint32_t hits, ok, exc, noResp, emu;
    uint32_t first, last;     // s desde el arranque
    uint8_t  lastExc;
    uint8_t  lastLen;
    uint8_t  lastData[8];
};
struct WatchEntry {
    uint32_t t;
    uint16_t reg, cnt;
    uint8_t  unit, fc, status, exc;
    bool     emu;
    uint8_t  dataLen;
    uint8_t  data[8];
};

const int MAX_WATCH_REGS = 64;
const int MAX_WATCH_LOG  = 400;
WatchReg   watchRegs[MAX_WATCH_REGS];
int        watchRegCount = 0;
WatchEntry watchLog[MAX_WATCH_LOG];
int        watchHead = 0, watchCount = 0;
uint32_t   watchTotal = 0;          // Peticiones registradas desde el último borrado
uint32_t   watchRegsOverflow = 0;   // Combinaciones que no cupieron en el catálogo
uint32_t   watchSince = 0;          // s del arranque en que empezó el registro
SemaphoreHandle_t watchMutex;

static WatchStatus watchStatusOf(const ModbusTransaction& tx) {
    if (!tx.requestOk)  return WS_MALFORMED;
    if (!tx.responseOk) return WS_NO_RESP;
    if (tx.errorCode)   return WS_EXC;
    return WS_OK;
}

void watchClear() {
    if (xSemaphoreTake(watchMutex, pdMS_TO_TICKS(200)) != pdTRUE) return;
    watchRegCount = 0; watchHead = 0; watchCount = 0;
    watchTotal = 0; watchRegsOverflow = 0;
    watchSince = millis() / 1000;
    xSemaphoreGive(watchMutex);
}

// Llamar con cada transacción; solo guarda las de cfg.watchIP
void watchRecord(const ModbusTransaction& tx) {
    if (!cfg.watchOn || cfg.watchIP[0] == '\0' || strcmp(tx.clientIP, cfg.watchIP) != 0) return;
    if (xSemaphoreTake(watchMutex, pdMS_TO_TICKS(50)) != pdTRUE) return;

    WatchStatus st = watchStatusOf(tx);
    uint8_t dl = tx.resDataLen > 8 ? 8 : tx.resDataLen;

    WatchEntry& e = watchLog[watchHead];
    e.t = tx.timestamp; e.unit = tx.unitID; e.fc = tx.funcCode;
    e.reg = tx.regAddress; e.cnt = tx.regCount;
    e.status = st; e.exc = tx.errorCode; e.emu = tx.emulated;
    e.dataLen = dl; memcpy(e.data, tx.resData, dl);
    watchHead = (watchHead + 1) % MAX_WATCH_LOG;
    if (watchCount < MAX_WATCH_LOG) watchCount++;
    watchTotal++;

    if (st != WS_MALFORMED) {
        WatchReg* r = nullptr;
        for (int k = 0; k < watchRegCount; k++) {
            WatchReg& c = watchRegs[k];
            if (c.unit == tx.unitID && c.fc == tx.funcCode && c.reg == tx.regAddress && c.cnt == tx.regCount) { r = &c; break; }
        }
        if (!r && watchRegCount < MAX_WATCH_REGS) {
            r = &watchRegs[watchRegCount++];
            memset(r, 0, sizeof(*r));
            r->unit = tx.unitID; r->fc = tx.funcCode; r->reg = tx.regAddress; r->cnt = tx.regCount;
            r->first = tx.timestamp;
        }
        if (r) {
            r->hits++;
            r->last = tx.timestamp;
            if (st == WS_OK)      r->ok++;
            if (st == WS_EXC)   { r->exc++; r->lastExc = tx.errorCode; }
            if (st == WS_NO_RESP) r->noResp++;
            if (tx.emulated)      r->emu++;
            if (st == WS_OK)    { r->lastLen = dl; memcpy(r->lastData, tx.resData, dl); }
        } else {
            watchRegsOverflow++;
        }
    }
    xSemaphoreGive(watchMutex);
}

static const char* watchStatusStr(uint8_t st, bool emu) {
    switch (st) {
        case WS_OK:       return emu ? "EMU_OK"  : "OK";
        case WS_EXC:      return emu ? "EMU_EXC" : "EXC";
        case WS_NO_RESP:  return "NO_RESP";
        default:          return "MALFORMED";
    }
}

static String watchHex(const uint8_t* d, uint8_t n) {
    char buf[32];
    bytesToHexStr(d, n, buf, sizeof(buf));
    return String(buf);
}

// /watch.csv — catálogo + últimas peticiones del cliente vigilado.
// Se envía por trozos para no montar todo el CSV en RAM.
void handleWatchCsv() {
    String fname = String("client_watch_") + (cfg.watchIP[0] ? cfg.watchIP : "none") + ".csv";
    webServer.sendHeader("Content-Disposition", "attachment; filename=" + fname);
    webServer.setContentLength(CONTENT_LENGTH_UNKNOWN);
    webServer.send(200, "text/csv", "");

    String chunk;
    chunk.reserve(2048);
    chunk  = "# modbusproxy " + FIRMWARE_VERSION + " - vigilancia de cliente\r\n";
    chunk += "# IP," + String(cfg.watchIP) + ",activa," + (cfg.watchOn ? "si" : "no");
    chunk += ",uptime_s," + String(millis() / 1000) + ",desde_s," + String(watchSince);
    chunk += ",emulador," + String(cfg.emuOn ? "si" : "no") + "\r\n";

    if (xSemaphoreTake(watchMutex, pdMS_TO_TICKS(500)) != pdTRUE) {
        webServer.sendContent(chunk + "# ERROR: registro ocupado, reintenta\r\n");
        webServer.sendContent("");
        return;
    }
    chunk += "# total_peticiones," + String(watchTotal) + ",combinaciones," + String(watchRegCount);
    chunk += ",fuera_de_catalogo," + String(watchRegsOverflow) + "\r\n\r\n";
    chunk += "# CATALOGO\r\nUnitID,FuncCode,Registro,Cantidad,Peticiones,OK,Excepciones,SinRespuesta,Emuladas,";
    chunk += "Primera_s,Ultima_s,UltimaExc,UltimosDatosOK\r\n";
    for (int k = 0; k < watchRegCount; k++) {
        const WatchReg& r = watchRegs[k];
        char fc[6], ex[6];
        snprintf(fc, sizeof(fc), "0x%02X", r.fc);
        if (r.lastExc) snprintf(ex, sizeof(ex), "0x%02X", r.lastExc); else strcpy(ex, "-");
        chunk += String(r.unit) + "," + fc + "," + String(r.reg) + "," + String(r.cnt) + ",";
        chunk += String(r.hits) + "," + String(r.ok) + "," + String(r.exc) + "," + String(r.noResp) + ",";
        chunk += String(r.emu) + "," + String(r.first) + "," + String(r.last) + "," + ex + ",";
        chunk += "\"" + watchHex(r.lastData, r.lastLen) + "\"\r\n";
        if (chunk.length() > 1500) { webServer.sendContent(chunk); chunk = ""; }
    }
    chunk += "\r\n# PETICIONES (mas reciente primero)\r\nTiempo_s,UnitID,FuncCode,Registro,Cantidad,Estado,ExcCode,Datos\r\n";
    for (int n = 0; n < watchCount; n++) {
        int idx = ((watchHead - 1 - n) % MAX_WATCH_LOG + MAX_WATCH_LOG) % MAX_WATCH_LOG;
        const WatchEntry& e = watchLog[idx];
        char fc[6], ex[6];
        snprintf(fc, sizeof(fc), "0x%02X", e.fc);
        if (e.exc) snprintf(ex, sizeof(ex), "0x%02X", e.exc); else strcpy(ex, "-");
        chunk += String(e.t) + "," + String(e.unit) + "," + fc + "," + String(e.reg) + "," + String(e.cnt) + ",";
        chunk += String(watchStatusStr(e.status, e.emu)) + "," + ex + ",\"" + watchHex(e.data, e.dataLen) + "\"\r\n";
        if (chunk.length() > 1500) { webServer.sendContent(chunk); chunk = ""; }
    }
    xSemaphoreGive(watchMutex);
    webServer.sendContent(chunk);
    webServer.sendContent("");   // fin de la respuesta por trozos
}

void handleWatchClear() {
    watchClear();
    webServer.sendHeader("Location", "/log");
    webServer.send(303, "text/plain", "");
}

// Bloque de la página /log: estado de la vigilancia y catálogo
void appendWatchSection(String& html) {
    html += "<div style='border:1px solid #333;border-radius:6px;padding:12px 14px;margin-bottom:18px;'>";
    html += "<h3 style='color:#a0c4ff;margin:0 0 8px;'>";
    html += L->watch_h3;
    html += "</h3>";
    if (!cfg.watchOn || cfg.watchIP[0] == '\0') {
        html += "<p class='info'>";
        html += L->watch_off;
        html += "</p></div>";
        return;
    }
    html += "<div class='toolbar'><span class='info'>IP: <strong>" + String(cfg.watchIP) + "</strong></span>";
    html += "<span class='info'>";
    html += L->watch_total;
    html += "<strong>" + String(watchTotal) + "</strong></span>";
    html += "<span class='info'>";
    html += L->watch_emu_state;
    html += cfg.emuOn ? "<span class='badge-ok'>ON</span>" : "<span class='badge-warn'>OFF</span>";
    html += "</span><a href='/watch.csv' class='btn btn-blue'>";
    html += L->watch_download;
    html += "</a><form method='POST' action='/watch/clear' style='margin:0' onsubmit='return confirm(\"";
    html += L->watch_clear_confirm;
    html += "\")'><button class='btn' style='background:#555;color:#fff;'>";
    html += L->watch_clear;
    html += "</button></form></div>";

    html += "<table><tr><th>";
    html += L->log_col_unit;   html += "</th><th>";
    html += L->log_col_func;   html += "</th><th>";
    html += L->log_col_reg;    html += "</th><th>";
    html += L->log_col_qty;    html += "</th><th>";
    html += L->watch_col_hits; html += "</th><th>OK</th><th>";
    html += L->log_col_exc;    html += "</th><th>NO RESP</th><th>EMU</th><th>";
    html += L->watch_col_last; html += "</th><th>";
    html += L->watch_col_data; html += "</th></tr>";
    if (xSemaphoreTake(watchMutex, pdMS_TO_TICKS(200)) == pdTRUE) {
        if (watchRegCount == 0) {
            html += "<tr><td colspan='11' style='text-align:center;color:#666;padding:12px;'>";
            html += L->log_no_entries;
            html += "</td></tr>";
        }
        for (int k = 0; k < watchRegCount; k++) {
            const WatchReg& r = watchRegs[k];
            char fc[6], ex[16];
            snprintf(fc, sizeof(fc), "0x%02X", r.fc);
            if (r.exc) snprintf(ex, sizeof(ex), "%lu (0x%02X)", (unsigned long)r.exc, r.lastExc);
            else       strcpy(ex, "0");
            html += "<tr><td>" + String(r.unit) + "</td><td class='fc'>" + fc + "</td>";
            html += "<td style='font-family:monospace;'>" + String(r.reg) + "</td><td>" + String(r.cnt) + "</td>";
            html += "<td>" + String(r.hits) + "</td><td>" + String(r.ok) + "</td><td>" + ex + "</td>";
            html += "<td>" + String(r.noResp) + "</td><td>" + String(r.emu) + "</td>";
            html += "<td>" + String(r.last) + "s</td><td class='mono'>" + watchHex(r.lastData, r.lastLen) + "</td></tr>";
        }
        xSemaphoreGive(watchMutex);
    }
    html += "</table></div>";
}

// Sección de /config: vigilancia + emulador
void appendWatchConfigForm(String& html) {
    html += "<h3>";
    html += L->dbg_h3;
    html += "</h3>";

    html += "<div class='form-group'><label>";
    html += L->watch_enable;
    html += "</label><div class='radio-group'>";
    html += "<label><input type='radio' name='watchOn' value='1'";
    html += cfg.watchOn ? " checked" : "";
    html += "> ";
    html += L->tgt_check_on;
    html += "</label><label><input type='radio' name='watchOn' value='0'";
    html += !cfg.watchOn ? " checked" : "";
    html += "> ";
    html += L->opt_off;
    html += "</label></div><p class='section-note'>";
    html += L->watch_note;
    html += "</p></div>";

    html += "<div class='form-group'><label for='watchIP'>";
    html += L->watch_ip;
    html += "</label><input type='text' id='watchIP' name='watchIP' maxlength='15' placeholder='192.168.1.50' value='";
    html += htmlEscape(cfg.watchIP);
    html += "'></div>";

    html += "<div class='form-group'><label>";
    html += L->emu_enable;
    html += "</label><div class='radio-group'>";
    html += "<label><input type='radio' name='emuOn' value='1'";
    html += cfg.emuOn ? " checked" : "";
    html += "> ";
    html += L->tgt_check_on;
    html += "</label><label><input type='radio' name='emuOn' value='0'";
    html += !cfg.emuOn ? " checked" : "";
    html += "> ";
    html += L->opt_off;
    html += "</label></div><p class='section-note'>";
    html += L->emu_note;
    html += "</p></div>";

    html += "<div class='form-group'><label for='emuUnit'>";
    html += L->emu_src_unit;
    html += "</label><input type='number' id='emuUnit' name='emuUnit' min='0' max='255' value='";
    html += String(cfg.emuSrcUnit);
    html += "'></div>";

    html += "<div class='form-group'><label for='emuReg'>";
    html += L->emu_src_reg;
    html += "</label><input type='number' id='emuReg' name='emuReg' min='0' max='65535' value='";
    html += String(cfg.emuSrcReg);
    html += "'><p class='section-note'>";
    html += L->emu_src_note;
    html += "</p></div>";

    html += "<div class='form-group'><label>";
    html += L->emu_invert;
    html += "</label><div class='radio-group'>";
    html += "<label><input type='radio' name='emuInv' value='1'";
    html += cfg.emuInvert ? " checked" : "";
    html += "> ";
    html += L->opt_yes;
    html += "</label><label><input type='radio' name='emuInv' value='0'";
    html += !cfg.emuInvert ? " checked" : "";
    html += "> ";
    html += L->opt_no;
    html += "</label></div><p class='section-note'>";
    html += L->emu_invert_note;
    html += "</p></div>";
}

void readWatchConfigArgs(WebServer& srv) {
    if (srv.hasArg("watchOn")) cfg.watchOn = (srv.arg("watchOn") == "1");
    if (srv.hasArg("watchIP")) {
        String v = srv.arg("watchIP"); v.trim();
        IPAddress tmp;
        if (v.length() == 0 || tmp.fromString(v)) {
            strncpy(cfg.watchIP, v.c_str(), sizeof(cfg.watchIP) - 1);
            cfg.watchIP[sizeof(cfg.watchIP) - 1] = '\0';
        }
    }
    if (srv.hasArg("emuOn"))  cfg.emuOn     = (srv.arg("emuOn")  == "1");
    if (srv.hasArg("emuInv")) cfg.emuInvert = (srv.arg("emuInv") == "1");
    String v = srv.arg("emuUnit"); v.trim();
    if (v.length() > 0 && v.toInt() >= 0 && v.toInt() <= 255) cfg.emuSrcUnit = (uint8_t)v.toInt();
    v = srv.arg("emuReg"); v.trim();
    if (v.length() > 0 && v.toInt() >= 0 && v.toInt() <= 65535) cfg.emuSrcReg = (uint16_t)v.toInt();
}
