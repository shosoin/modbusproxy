// ====================================================================
// DIAGNÓSTICO: VIGILANCIA DE CLIENTE (modo debug, cfg.watchOn / cfg.watchIP)
//
// Registra TODAS las peticiones de una IP (p.ej. un cargador V2C) para
// hacer ingeniería inversa de qué registros pide y detectar si cambia:
//   - Catálogo: una fila por cada (Unit ID, función, registro, cantidad)
//     distinta, con contadores, primera/última vez y últimos datos.
//     Ocupa poco y cubre todo el tiempo desde el arranque o el borrado.
//   - Últimas MAX_WATCH_LOG peticiones de esa IP (buffer circular).
// Solo en RAM: se pierde al reiniciar. Descarga en /watch.csv.
// (El v2c-huawei-dongle-emulator de la 6.3-0 se quitó en la 6.4-0:
// los V2C tienen un modo "Huawei EMMA" nativo.)
// ====================================================================
#pragma once

// ----------------------- VIGILANCIA DE CLIENTE ----------------------
enum WatchStatus : uint8_t { WS_OK, WS_EXC, WS_NO_RESP, WS_MALFORMED };

struct WatchReg {
    uint8_t  unit, fc;
    uint16_t reg, cnt;
    uint32_t hits, ok, exc, noResp;
    uint32_t first, last;     // s desde el arranque
    uint8_t  lastExc;
    uint8_t  lastLen;
    uint8_t  lastData[8];
};
struct WatchEntry {
    uint32_t t;
    uint16_t reg, cnt;
    uint8_t  unit, fc, status, exc;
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
    e.status = st; e.exc = tx.errorCode;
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
            if (st == WS_OK)    { r->lastLen = dl; memcpy(r->lastData, tx.resData, dl); }
        } else {
            watchRegsOverflow++;
        }
    }
    xSemaphoreGive(watchMutex);
}

static const char* watchStatusStr(uint8_t st) {
    switch (st) {
        case WS_OK:       return "OK";
        case WS_EXC:      return "EXC";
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
    chunk += ",uptime_s," + String(millis() / 1000) + ",desde_s," + String(watchSince) + "\r\n";

    if (xSemaphoreTake(watchMutex, pdMS_TO_TICKS(500)) != pdTRUE) {
        webServer.sendContent(chunk + "# ERROR: registro ocupado, reintenta\r\n");
        webServer.sendContent("");
        return;
    }
    chunk += "# total_peticiones," + String(watchTotal) + ",combinaciones," + String(watchRegCount);
    chunk += ",fuera_de_catalogo," + String(watchRegsOverflow) + "\r\n\r\n";
    chunk += "# CATALOGO\r\nUnitID,FuncCode,Registro,Cantidad,Peticiones,OK,Excepciones,SinRespuesta,";
    chunk += "Primera_s,Ultima_s,UltimaExc,UltimosDatosOK\r\n";
    for (int k = 0; k < watchRegCount; k++) {
        const WatchReg& r = watchRegs[k];
        char fc[6], ex[6];
        snprintf(fc, sizeof(fc), "0x%02X", r.fc);
        if (r.lastExc) snprintf(ex, sizeof(ex), "0x%02X", r.lastExc); else strcpy(ex, "-");
        chunk += String(r.unit) + "," + fc + "," + String(r.reg) + "," + String(r.cnt) + ",";
        chunk += String(r.hits) + "," + String(r.ok) + "," + String(r.exc) + "," + String(r.noResp) + ",";
        chunk += String(r.first) + "," + String(r.last) + "," + ex + ",";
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
        chunk += String(watchStatusStr(e.status)) + "," + ex + ",\"" + watchHex(e.data, e.dataLen) + "\"\r\n";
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
    html += "<a href='/watch.csv' class='btn btn-blue'>";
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
    html += L->log_col_exc;    html += "</th><th>NO RESP</th><th>";
    html += L->watch_col_last; html += "</th><th>";
    html += L->watch_col_data; html += "</th></tr>";
    if (xSemaphoreTake(watchMutex, pdMS_TO_TICKS(200)) == pdTRUE) {
        if (watchRegCount == 0) {
            html += "<tr><td colspan='10' style='text-align:center;color:#666;padding:12px;'>";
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
            html += "<td>" + String(r.noResp) + "</td>";
            html += "<td>" + String(r.last) + "s</td><td class='mono'>" + watchHex(r.lastData, r.lastLen) + "</td></tr>";
        }
        xSemaphoreGive(watchMutex);
    }
    html += "</table></div>";
}

// Sección de /config: vigilancia de cliente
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
}
