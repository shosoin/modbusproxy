#include <Arduino.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SH110X.h>
#include <WiFi.h>
#include <ETH.h>
#include <ESP32Ping.h>
#include <WebServer.h>
#include <ArduinoOTA.h>
#include <Preferences.h>
#include <Update.h>
#include <esp_ota_ops.h>
#include "secrets.h"   // Valores default del primer arranque — EXCLUIDO DE GIT
#include <esp_wifi.h>
#include <esp_log.h>
#include "i18n/i18n.hpp"


#if CONFIG_IDF_TARGET_ESP32S3
  #define I2C_SDA 8
  #define I2C_SCL 9
#else
  #define I2C_SDA 33
  #define I2C_SCL 32
#endif


// ====================================================================
// CONFIGURACIÓN PERSISTENTE EN NVS (Non-Volatile Storage)
// Todos los valores arrancan con los defaults del firmware.
// Cualquier cambio desde la web se guarda en flash y sobrevive reinicios.
// ====================================================================
Preferences prefs;

// ====================================================================
// DISPOSITIVO DESTINO Y TEST DE CONEXIÓN DE ARRANQUE  (issue #12)
//
// Al arrancar, el proxy NO acepta clientes externos (Home Assistant...)
// hasta superar dos "peajes", ambos contra la IP de "Destino Modbus TCP"
// (cfg.modbusIP / cfg.modbusPort):
//   1. Ping ICMP a cfg.modbusIP (reintento cada 30 s hasta que responde;
//      una vez superado no se repite). Siempre activo. También se puede
//      lanzar a mano desde el menú OLED ("Test Ping").
//   2. Test Modbus (opcional, cfg.startupCheck), reintento cada 10 s.
//      Petición definida por 4 datos, todos persistentes en NVS:
//        - cfg.testUnitId    Unit ID al que se pregunta
//        - cfg.testFunc      Código de función (1..127). Default 0x03.
//        - cfg.testRegister  Registro inicial (campo "dirección" de la PDU)
//        - cfg.testRegCount  Número de registros (campo "cantidad", 16 bits)
//      Trama: [MBAP][Unit ID][FC][registro 2B][cantidad 2B]. Es el formato
//      de las lecturas FC01..FC04. En Custom se admite cualquier FC: con
//      FC05/06 esos 4 bytes serían dirección + VALOR A ESCRIBIR, y el
//      equipo se modificaría en cada intento. Es responsabilidad de quien
//      lo configura.
//      Se da por superado con cualquier respuesta Modbus válida:
//        a) respuesta normal (misma FC): con FC03/FC04 el texto ASCII leído
//           (cortado en el primer espacio) se muestra como modelo en OLED y
//           web; con otras FC se muestra "FCnn-OK"; o
//        b) excepción Modbus (FC | 0x80): el destino tiene el stack Modbus
//           vivo aunque rechace la petición.
//   Con startupCheck = false el peaje 2 se salta y la pasarela se abre
//   en cuanto responde el ping.
//
// IMPORTANTE: el Unit ID configurado solo afecta al test de arranque y a
// los diagnósticos del menú. Las peticiones de los clientes se reenvían
// tal cual, con su propio Unit ID, así que un cliente puede hablar con
// varios equipos (EMMA, inversores...) a través del proxy.
//
// Perfiles (TARGET_PROFILES): presets de los 4 datos. Al elegir EMMA o
// SUN2000 se cargan sus valores; el Unit ID sigue siendo editable y los
// otros 3 quedan fijos. CUSTOM permite editar los 4 libremente.
// En la web: subsección "Test Target" dentro de "Destino Modbus TCP".
//
// Persistencia: si las claves no existen en NVS (primer arranque o
// actualización desde un firmware anterior) se inicializan con los
// valores de la EMMA, que es lo que hacía el firmware hasta ahora.
// La NVS sobrevive a reinicios y a flasheos (USB u OTA); solo se pierde
// con un borrado completo de flash (pio run -t erase).
// ====================================================================
enum TargetProfileId : uint8_t {
    TARGET_EMMA    = 0,
    TARGET_SUN2000 = 1,
    TARGET_CUSTOM  = 2,
};

struct TargetProfile {
    const char* name;
    uint8_t     unitId;     // Unit ID sugerido (editable)
    uint8_t     func;       // Código de función (0x03 holding / 0x04 input...)
    uint16_t    reg;        // Registro inicial
    uint16_t    count;      // Número de registros
};

// Indexado por TargetProfileId. Para añadir un perfil: nueva entrada aquí
// (antes de Custom) y nuevo valor en el enum.
// Huawei exige leer las cadenas completas: el Model name de 30000 son
// 15 registros (30 bytes). Pedir menos devuelve excepción 0x03.
const TargetProfile TARGET_PROFILES[] = {
    //  nombre      ID   func   registro  nº regs
    { "EMMA",       0,   0x03,  30000,    15 },  // EMMA: Unit ID 0, reg 30000 = Model name (ASCII)
    { "SUN2000",    1,   0x03,  30000,    15 },  // Inversor SUN2000 (directo / SDongle): Unit ID 1 habitual
    { "Custom",     0,   0x03,  30000,    15 },  // Solo valores iniciales del formulario
};
const uint8_t TARGET_PROFILE_COUNT = sizeof(TARGET_PROFILES) / sizeof(TARGET_PROFILES[0]);


struct AppConfig {
    bool   useEthernet      = false;
    bool   useDHCP          = true;
    bool   rotateScreen     = false;
    char   wifiSSID[64]     = DEFAULT_WIFI_SSID;      // <- secrets.h
    char   wifiPass[64]     = DEFAULT_WIFI_PASSWORD;   // <- secrets.h
    char   modbusIP[16]     = DEFAULT_MODBUS_IP;       // <- secrets.h
    uint16_t modbusPort     = DEFAULT_MODBUS_PORT;     // <- secrets.h
    char   localIP[16]      = DEFAULT_LOCAL_IP;    // <- secrets.h
    char   gateway[16]      = DEFAULT_GATEWAY;     // <- secrets.h
    char   subnet[16]       = DEFAULT_SUBNET;      // <- secrets.h
    char   dns[16]          = DEFAULT_DNS;         // <- secrets.h
    char   otaPassword[32]  = DEFAULT_OTA_PASSWORD;    // <- secrets.h
    char   lang[3]          = "es";

    // --- Dispositivo destino / test de arranque (ver bloque de arriba) ---
    // Defaults = EMMA (comportamiento del firmware anterior)
    uint8_t  targetProfile  = TARGET_EMMA;   // TargetProfileId
    bool     startupCheck   = true;          // false = saltar el peaje 2
    uint8_t  testUnitId     = 0;             // Unit ID
    uint8_t  testFunc       = 0x03;          // Código de función (1..127)
    uint16_t testRegister   = 30000;         // Registro inicial
    uint16_t testRegCount   = 15;            // Número de registros
};

AppConfig cfg;

// Trama Modbus TCP del test con la función, registro y nº de registros de cfg
void buildTestRequest(uint8_t unitId, uint8_t frame[12]) {
    const uint8_t f[12] = { 0x00, 0x01, 0x00, 0x00, 0x00, 0x06, unitId, cfg.testFunc,
                            (uint8_t)(cfg.testRegister >> 8), (uint8_t)(cfg.testRegister & 0xFF),
                            (uint8_t)(cfg.testRegCount >> 8), (uint8_t)(cfg.testRegCount & 0xFF) };
    memcpy(frame, f, 12);
}

// Clasificación de la respuesta: normal = misma FC; excepción = FC | 0x80
bool isTestReply(uint8_t fc)     { return fc == cfg.testFunc; }
bool isTestException(uint8_t fc) { return fc == (uint8_t)(cfg.testFunc | 0x80); }

// Texto ASCII de una respuesta FC03/FC04 (no imprimibles -> espacio).
// "" si la FC no devuelve registros o el byte count no cabe en la PDU.
String testReplyText(const uint8_t* pdu, uint16_t pduLen) {
    if ((cfg.testFunc != 0x03 && cfg.testFunc != 0x04) || pduLen < 2) return "";
    uint8_t n = pdu[1];
    if (n == 0 || n > pduLen - 2) return "";
    String out;
    out.reserve(n);
    for (uint8_t i = 0; i < n; i++) {
        char c = (char)pdu[2 + i];
        out += (c >= 32 && c <= 126) ? c : ' ';
    }
    return out;
}

// Modelo a mostrar tras una respuesta normal del test
String testReplyLabel(const uint8_t* pdu, uint16_t pduLen) {
    String txt = testReplyText(pdu, pduLen);
    txt.trim();
    if (txt.length() > 0) return txt;
    if (cfg.testFunc == 0x03 || cfg.testFunc == 0x04) return "UNKNOWN";
    return "FC" + String(cfg.testFunc) + "-OK";
}

// Persistencia de los campos de destino (compartida por /config y Setup)
void saveTargetConfig(Preferences& p) {
    p.putUChar ("tgtProf", cfg.targetProfile);
    p.putBool  ("tstOn",   cfg.startupCheck);
    p.putUChar ("tstId",   cfg.testUnitId);
    p.putUChar ("tstFc",   cfg.testFunc);
    p.putUShort("tstReg",  cfg.testRegister);
    p.putUShort("tstCnt",  cfg.testRegCount);
}

// Cambia a true para que el proximo arranque entre en modo Setup.
// Solo afecta a dispositivos sin NVS configurada (virgen o borrada).
// Para forzar Setup en un dispositivo ya configurado usa Factory Reset desde /config.
const bool SETUP_NEEDED = true;

void loadConfig() {
    prefs.begin("proxycfg", true); // read-only
    cfg.useEthernet  = prefs.getBool  ("useEth",     false);
    cfg.useDHCP      = prefs.getBool  ("useDHCP",    false);
    cfg.rotateScreen = prefs.getBool  ("rotScr",     false);
    prefs.getString("wifiSSID",  cfg.wifiSSID,    sizeof(cfg.wifiSSID));
    prefs.getString("wifiPass",  cfg.wifiPass,    sizeof(cfg.wifiPass));
    prefs.getString("modbusIP",  cfg.modbusIP,    sizeof(cfg.modbusIP));
    cfg.modbusPort   = prefs.getUShort("modbusPort", 502);
    prefs.getString("localIP",   cfg.localIP,     sizeof(cfg.localIP));
    prefs.getString("gateway",   cfg.gateway,     sizeof(cfg.gateway));
    prefs.getString("subnet",    cfg.subnet,      sizeof(cfg.subnet));
    prefs.getString("dns",       cfg.dns,         sizeof(cfg.dns));
    prefs.getString("otaPass",   cfg.otaPassword, sizeof(cfg.otaPassword));
    prefs.getString("lang",      cfg.lang,        sizeof(cfg.lang));
    // Test de arranque: si la clave no existe (firmware anterior) -> valores EMMA
    const TargetProfile& emma = TARGET_PROFILES[TARGET_EMMA];
    cfg.targetProfile = prefs.getUChar ("tgtProf", TARGET_EMMA);
    cfg.startupCheck  = prefs.getBool  ("tstOn",   true);
    cfg.testUnitId    = prefs.getUChar ("tstId",   emma.unitId);
    cfg.testFunc      = prefs.getUChar ("tstFc",   emma.func);
    cfg.testRegister  = prefs.getUShort("tstReg",  emma.reg);
    cfg.testRegCount  = prefs.getUShort("tstCnt",  emma.count);
    if (cfg.targetProfile >= TARGET_PROFILE_COUNT) cfg.targetProfile = TARGET_EMMA;
    if (cfg.testFunc < 1 || cfg.testFunc > 127) cfg.testFunc = emma.func;
    prefs.end();
    i18nInit(cfg.lang);
}

void saveConfig() {
    prefs.begin("proxycfg", false); // read-write
    prefs.putBool  ("useEth",     cfg.useEthernet);
    prefs.putBool  ("useDHCP",    cfg.useDHCP);
    prefs.putBool  ("rotScr",     cfg.rotateScreen);
    prefs.putString("wifiSSID",   cfg.wifiSSID);
    prefs.putString("wifiPass",   cfg.wifiPass);
    prefs.putString("modbusIP",   cfg.modbusIP);
    prefs.putUShort("modbusPort", cfg.modbusPort);
    prefs.putString("localIP",    cfg.localIP);
    prefs.putString("gateway",    cfg.gateway);
    prefs.putString("subnet",     cfg.subnet);
    prefs.putString("dns",        cfg.dns);
    prefs.putString("otaPass",    cfg.otaPassword);
    prefs.putString("lang",       cfg.lang);
    saveTargetConfig(prefs);
    prefs.putBool("runSetup", false);
    prefs.end();
}

// IPs en tiempo de ejecucion (se rellenan desde cfg al arrancar)
IPAddress local_IP;
IPAddress gateway_IP;
IPAddress subnet_IP;
IPAddress dns_IP;
IPAddress targetModbusIP;

const int BOTON_OK    = 4;
const int BOTON_BACK  = 14;
const int BOTON_MAS   = 15;
const int BOTON_MENOS = 39;

// MODBUS_FIXED_ID / MODBUS_TEST_REG ya no son constantes: ahora son
// configurables desde la web (cfg.testUnitId, cfg.testRegister...).
// Ver bloque "DISPOSITIVO DESTINO Y TEST DE CONEXIÓN DE ARRANQUE".
const uint32_t RECONNECT_DELAY = 100;   // ms mínimos entre reconexiones al backend

// Versión del firmware: cambiar SOLO aquí. La leen también el CI (nombre de
// la Release) y pre_upload.py.
#define FW_VERSION "6.2-0"
const String FIRMWARE_VERSION = FW_VERSION;

// Marca del proyecto incrustada en el binario. La pestaña Firmware la busca
// en el .bin que se sube (navegador y ESP32) para comprobar que es un
// firmware de este proyecto y leer su versión. Formato: MBPXY-FW:<versión>;
// Se imprime por Serial al arrancar para que el linker no la elimine.
const char FW_MARKER[] = "MBPXY-FW:" FW_VERSION ";";
// ====================================================================

// Máquina de estados extendida
enum BackendState { BK_STARTUP_PING, BK_PING_ERR, BK_WAITING, BK_STANDBY, BK_CONNECTED, BK_CON_ERR, BK_PAUSED, BK_SHUTDOWN };
BackendState currentBackendState = BK_STARTUP_PING;

// Variables de Bloqueo y Ping
bool pingSuccess = false;
bool isPaused = false;
bool otaInProgress = false;
uint32_t lastPingTime = 0;
const uint32_t pingRetryInterval = 30000;
int pingCountdown = 0;

// Variables para la consulta de primado
String emmaDeviceModel = "BUSCANDO...";
bool checkEmmaStartup = true;
uint32_t lastEmmaCheckTime = 0;

// Variables globales de depuración Web
String emmaDebugStage = "Inactivo";
String emmaDebugHexSent = "-";
String emmaDebugHexReceived = "-";
String emmaDebugError = "Esperando red e inicio de test...";
uint32_t emmaDebugAttempts = 0;

// ====================================================================
// REGISTRO CIRCULAR DE TRANSACCIONES MODBUS (LOG)
// ====================================================================
struct ModbusTransaction {
    uint32_t timestamp;      // millis() / 1000
    char     clientIP[16];   // IP origen del cliente
    uint8_t  unitID;         // Unit ID Modbus
    uint8_t  funcCode;       // Código de función
    uint16_t regAddress;     // Dirección de registro (de la request)
    uint16_t regCount;       // Cantidad de registros (de la request)
    char     destIP[16];     // IP destino (EMMA/inversor)
    bool     requestOk;      // Trama de request bien formada
    bool     responseOk;     // Respuesta recibida y válida
    uint8_t  errorCode;      // 0 = sin error; otro = código excepción Modbus
    char     reqHex[80];     // Bytes hex de la request completa
    char     resHex[80];     // Bytes hex de la response completa
};

const int MAX_TX_LOG = 200;
ModbusTransaction txLog[MAX_TX_LOG];
int txLogHead  = 0;   // Índice circular: siguiente posición de escritura
int txLogCount = 0;   // Cuántas entradas válidas hay (0..MAX_TX_LOG)
SemaphoreHandle_t txLogMutex;

// Convierte un bloque de bytes en cadena HEX separada por espacios
void bytesToHexStr(const uint8_t* data, size_t len, char* out, size_t outLen) {
    out[0] = '\0';
    size_t pos = 0;
    for (size_t i = 0; i < len && pos + 3 < outLen; i++) {
        uint8_t b = data[i];
        out[pos++] = "0123456789ABCDEF"[b >> 4];
        out[pos++] = "0123456789ABCDEF"[b & 0x0F];
        if (i + 1 < len && pos + 1 < outLen - 2) out[pos++] = ' ';
    }
    out[pos] = '\0';
}

void logTransaction(const ModbusTransaction &tx) {
    if (xSemaphoreTake(txLogMutex, pdMS_TO_TICKS(50)) == pdTRUE) {
        txLog[txLogHead] = tx;
        txLogHead = (txLogHead + 1) % MAX_TX_LOG;
        if (txLogCount < MAX_TX_LOG) txLogCount++;
        xSemaphoreGive(txLogMutex);
    }
}


#define DIRECCION_I2C 0x3C
#define ANCHO_PANTALLA 128
#define ALTO_PANTALLA 64
Adafruit_SH1106G display(ANCHO_PANTALLA, ALTO_PANTALLA, &Wire, -1);

WiFiServer proxyServer(502);
WebServer webServer(80);

const int MAX_CLIENTS = 4;
WiFiClient clients[MAX_CLIENTS];
WiFiClient backendClient;
SemaphoreHandle_t backendMutex;
uint32_t lastBackendConnectAttempt = 0;
bool pendingShutdown = false;

struct ClientStats {
    IPAddress ip;
    uint32_t requestCount = 0;
    uint32_t lastRequestTimestamp = 0;
    bool isUsed = false;
};
const int MAX_TRACKED_IPS = 10;
ClientStats trackedClients[MAX_TRACKED_IPS];

enum MenuState {
    MENU_IDLE, MENU_MAIN, MENU_CLIENTS_LIST, MENU_CLIENTS_DETAIL,
    MENU_TEST_PING, MENU_TEST_FIXED, MENU_TEST_SCAN, MENU_SHUTDOWN,
    MENU_ABOUT
};
MenuState currentMenuState = MENU_IDLE;
int currentMenuOption = 0;
int selectedClientIdx = 0;
String diagnosticResult = "Pulse OK para Test";

bool okPressed = false; bool backPressed = false;
bool masPressed = false; bool menosPressed = false;
bool lastOkState = HIGH; bool lastBackState = HIGH;
bool lastMasState = HIGH; bool lastMenosState = HIGH;

bool readExact(WiFiClient &client, uint8_t* buffer, size_t length, uint32_t timeoutMs = 500);
void updateClientStats(IPAddress ip);
void taskModbusProxy(void *parameter);
void checkButtons();
void handleNavigation();
void renderUI();
void ejecutarTestPing();
void ejecutarTestModbusFijo();
void ejecutarEscanerModbus();
void ejecutarApagado();
int getActiveClientCount();
void handleWebRoot();
void handleWebShutdown();
void handleApiStatus();
void handleWebLog();
void handleWebLogCsv();
void handleWebConfig();
void handleWebConfigSave();
void handleFactoryReset();
void handleReboot();
void handleWifiScan();
void handleWebFirmware();
void handleFirmwareUpload();
void handleFirmwareUploadDone();
String buildNavBar(const String &activePage);

// ====================================================================
// SUBSECCIÓN "TEST TARGET" — compartida por /config y Setup.
// Se inserta dentro de "Destino Modbus TCP", justo tras IP y puerto.
// lblClass: clase CSS de los <label> de cada página ("" o "lbl").
// ====================================================================
void appendTargetConfigForm(String& html, const char* lblClass) {
    String lbl = String("<label class='") + lblClass + "'";

    html += F("<div style='border:1px solid #333;border-radius:6px;padding:12px 14px 2px;margin-bottom:18px;'>");
    html += F("<h4 style='color:#a0c4ff;margin:0 0 6px;'>");
    html += L->tgt_h3;
    html += "</h4><p class='section-note'>";
    html += L->tgt_note;
    html += "</p>";

    // Perfil
    html += "<div class='form-group'>" + lbl + " for='tgtProf'>";
    html += L->tgt_profile;
    html += "</label><select id='tgtProf' name='tgtProf' onchange='tgtChg(true)'>";
    for (uint8_t i = 0; i < TARGET_PROFILE_COUNT; i++) {
        html += "<option value='" + String(i) + "'";
        if (cfg.targetProfile == i) html += " selected";
        html += ">";
        html += (i == TARGET_CUSTOM) ? L->tgt_custom : TARGET_PROFILES[i].name;
        html += "</option>";
    }
    html += "</select></div>";

    // Aviso de responsabilidad: solo visible con perfil Custom
    html += "<div class='warn' id='tstWarn'>";
    html += L->tgt_custom_warn;
    html += "</div>";

    // Habilitar / deshabilitar test
    html += "<div class='form-group'>" + lbl + ">";
    html += L->tgt_check;
    html += "</label><div class='radio-group'>";
    html += "<label><input type='radio' name='tstOn' value='1' onchange='tgtChg(false)'";
    html += (cfg.startupCheck ? " checked" : "");
    html += "> ";
    html += L->tgt_check_on;
    html += "</label><label><input type='radio' name='tstOn' value='0' onchange='tgtChg(false)'";
    html += (!cfg.startupCheck ? " checked" : "");
    html += "> ";
    html += L->tgt_check_off;
    html += "</label></div></div>";

    // Los 4 datos de la petición (se atenúan si el test está desactivado).
    // EMMA/SUN2000: Unit ID editable, el resto fijo por el perfil. Custom: todo editable.
    html += "<div id='tstFields'>";

    html += "<div class='form-group'>" + lbl + " for='tstId'>";
    html += L->tgt_unit_id;
    html += "</label><input type='number' id='tstId' name='tstId' min='0' max='255' value='";
    html += String(cfg.testUnitId);
    html += "'><p class='section-note'>";
    html += L->tgt_unit_note;
    html += "</p></div>";

    html += "<div class='form-group'>" + lbl + " for='tstFc'>";
    html += L->tgt_func;
    html += "</label><input type='number' id='tstFc' name='tstFc' min='1' max='127' value='";
    html += String(cfg.testFunc);
    html += "'><p class='section-note'>";
    html += L->tgt_func_note;
    html += "</p></div>";

    html += "<div class='form-group'>" + lbl + " for='tstReg'>";
    html += L->tgt_register;
    html += "</label><input type='number' id='tstReg' name='tstReg' min='0' max='65535' value='";
    html += String(cfg.testRegister);
    html += "'></div>";

    html += "<div class='form-group'>" + lbl + " for='tstCnt'>";
    html += L->tgt_reg_count;
    html += "</label><input type='number' id='tstCnt' name='tstCnt' min='0' max='65535' value='";
    html += String(cfg.testRegCount);
    html += "'></div>";

    html += "</div></div>";  // fin tstFields + caja Test Target

    // JS: al cambiar de perfil carga sus valores; bloquea func/reg/nº salvo en Custom.
    // TGT = [[unitId, func, reg, count], ...] indexado por TargetProfileId
    html += "<script>var TGT=[";
    for (uint8_t i = 0; i < TARGET_PROFILE_COUNT; i++) {
        const TargetProfile& t = TARGET_PROFILES[i];
        if (i) html += ",";
        html += "[" + String(t.unitId) + "," + String(t.func) + "," + String(t.reg) + "," + String(t.count) + "]";
    }
    html += "];function tgtChg(u){var g=function(i){return document.getElementById(i);};";
    html += "var p=+g('tgtProf').value,c=(p==" + String(TARGET_CUSTOM) + ");";
    html += "if(u&&!c){g('tstId').value=TGT[p][0];g('tstFc').value=TGT[p][1];g('tstReg').value=TGT[p][2];g('tstCnt').value=TGT[p][3];}";
    html += "g('tstWarn').style.display=c?'':'none';g('tstFc').readOnly=!c;g('tstReg').readOnly=!c;g('tstCnt').readOnly=!c;";
    html += "var on=document.querySelector('input[name=tstOn][value=\"1\"]').checked;";
    html += "g('tstFields').style.opacity=on?'':'.45';}";
    html += "tgtChg(false);</script>";
}

// Vuelca los campos POST del formulario de destino en cfg.
// Con perfil EMMA/SUN2000 se fuerzan func/reg/nº del perfil (el Unit ID se respeta).
void readTargetConfigArgs(WebServer& srv) {
    int prof = srv.arg("tgtProf").toInt();
    if (srv.hasArg("tgtProf") && prof >= 0 && prof < TARGET_PROFILE_COUNT) cfg.targetProfile = (uint8_t)prof;

    if (srv.hasArg("tstOn")) cfg.startupCheck = (srv.arg("tstOn") == "1");

    String val = srv.arg("tstId"); val.trim();
    if (val.length() > 0 && val.toInt() >= 0 && val.toInt() <= 255) cfg.testUnitId = (uint8_t)val.toInt();

    if (cfg.targetProfile != TARGET_CUSTOM) {
        const TargetProfile& t = TARGET_PROFILES[cfg.targetProfile];
        cfg.testFunc     = t.func;
        cfg.testRegister = t.reg;
        cfg.testRegCount = t.count;
        return;
    }

    val = srv.arg("tstFc"); val.trim();
    if (val.length() > 0 && val.toInt() >= 1 && val.toInt() <= 127) cfg.testFunc = (uint8_t)val.toInt();

    val = srv.arg("tstReg"); val.trim();
    if (val.length() > 0 && val.toInt() >= 0 && val.toInt() <= 65535) cfg.testRegister = (uint16_t)val.toInt();

    val = srv.arg("tstCnt"); val.trim();
    if (val.length() > 0 && val.toInt() >= 0 && val.toInt() <= 65535) cfg.testRegCount = (uint16_t)val.toInt();
}

// Modo setup: AP WiFi + portal cautivo para configuracion inicial
// Requiere que display ya este declarado (Adafruit_SH1106G) y FIRMWARE_VERSION definido
#include "setup_mode.hpp"

// Pestaña Firmware: actualización desde la web + validación/rollback
#include "web_update.hpp"

void setupOTA() {
    ArduinoOTA.setPort(3232);
    ArduinoOTA.setHostname("Proxy-Huawei");
    ArduinoOTA.setPassword(cfg.otaPassword);

    ArduinoOTA.onStart([]() {
        beginFirmwareUpdate("MODO OTA ACTIVADO");
    });

    ArduinoOTA.onEnd([]() {
        display.clearDisplay();
        display.setTextSize(2);
        display.setCursor(12, 25);
        display.println("SUCCESS!!");
        display.display();
        delay(1000);
    });

    ArduinoOTA.onProgress([](unsigned int progress, unsigned int total) {
        drawUpdateProgress("UPDATING (OTA)", progress / (total / 100));
    });

    ArduinoOTA.onError([](ota_error_t error) {
        otaInProgress = false;
        display.clearDisplay();
        display.setTextSize(1);
        display.setCursor(0, 0);
        display.println("ERROR OTA");
        display.setCursor(0, 20);
        if (error == OTA_AUTH_ERROR) display.println("Fallo Autorizacion");
        else if (error == OTA_BEGIN_ERROR) display.println("Fallo Inicio");
        else if (error == OTA_CONNECT_ERROR) display.println("Fallo Conexion");
        else if (error == OTA_RECEIVE_ERROR) display.println("Fallo Recepcion");
        else if (error == OTA_END_ERROR) display.println("Fallo Fin");
        display.display();
        delay(3000);
    });

    ArduinoOTA.begin();
}

void setup() {
    Serial.begin(115200);
    esp_log_level_set("*", ESP_LOG_NONE);
    initFirmwareValidation();   // ¿firmware recién actualizado pendiente de validar?

    // Comprobar si debemos entrar en modo Setup.
    // "runSetup"=true  → entrar en Setup  (default true = dispositivo virgen)
    // "runSetup"=false → arranque normal
    {
        Preferences _p;
        _p.begin("proxycfg", true);
        bool goSetup = _p.getBool("runSetup", SETUP_NEEDED); // default: virgen → Setup
        _p.end();
        if (goSetup) {
            markFirmwareValid(); // llegar al portal de Setup basta para dar el firmware por bueno
            loadConfig(); // poblar cfg con NVS/defaults antes de mostrar el setup
            Wire.begin(I2C_SDA, I2C_SCL);
            if (!display.begin(DIRECCION_I2C, true)) {}
            runSetupMode(); // nunca retorna
        }
    }

    // Cargar configuracion persistente desde NVS.
    // Si es el primer arranque, el struct ya tiene los defaults del firmware.
    loadConfig();

    // Convertir strings de cfg a objetos IPAddress para el stack de red
    local_IP.fromString(cfg.localIP);
    gateway_IP.fromString(cfg.gateway);
    subnet_IP.fromString(cfg.subnet);
    dns_IP.fromString(cfg.dns);
    targetModbusIP.fromString(cfg.modbusIP);

    // Peaje 2 (test Modbus de arranque) deshabilitable desde /config
    checkEmmaStartup = cfg.startupCheck;
    if (!checkEmmaStartup) emmaDeviceModel = "N/A (test off)";

    pinMode(BOTON_OK, INPUT_PULLUP); pinMode(BOTON_BACK, INPUT_PULLUP);
    pinMode(BOTON_MAS, INPUT_PULLUP); pinMode(BOTON_MENOS, INPUT);

    Wire.begin(I2C_SDA, I2C_SCL);
    //if (!display.begin(DIRECCION_I2C, true)) for (;;);
    bool hasDisplay = display.begin(DIRECCION_I2C, true);
    Serial.println(hasDisplay ? "OLED OK" : "OLED nincs, folytatas nelkule");
    if (cfg.rotateScreen) display.setRotation(2);

    display.clearDisplay();
    display.setTextSize(1);
    display.setTextColor(SH110X_WHITE);
    display.setCursor(0, 10);
    display.println("INICIANDO PROXY...");
    display.println("Modbus TCP v3.2 (HA)");
    display.display();

    if (cfg.useEthernet) {
        ETH.begin(1, 16, 23, 18, ETH_PHY_LAN8720, ETH_CLOCK_GPIO0_IN);
        if (!cfg.useDHCP) ETH.config(local_IP, gateway_IP, subnet_IP, dns_IP);
    } else {
        if (!cfg.useDHCP) WiFi.config(local_IP, gateway_IP, subnet_IP, dns_IP);
        WiFi.begin(cfg.wifiSSID, cfg.wifiPass);
    }

    delay(500);
    setupOTA();

    webServer.on("/",               handleWebRoot);
    webServer.on("/apagar",         handleWebShutdown);
    webServer.on("/api/status",     handleApiStatus);
    webServer.on("/log",            handleWebLog);
    webServer.on("/log.csv",        handleWebLogCsv);
    webServer.on("/config",         HTTP_GET,  handleWebConfig);
    webServer.on("/config/save",    HTTP_POST, handleWebConfigSave);
    webServer.on("/factory-reset",  HTTP_POST, handleFactoryReset);
    webServer.on("/reboot",         HTTP_POST, handleReboot);
    webServer.on("/wifi-scan",      HTTP_GET,  handleWifiScan);
    webServer.on("/firmware",        HTTP_GET,  handleWebFirmware);
    webServer.on("/firmware/upload", HTTP_POST, handleFirmwareUploadDone, handleFirmwareUpload);
    webServer.begin();

    backendMutex = xSemaphoreCreateMutex();
    txLogMutex   = xSemaphoreCreateMutex();

    // ----------------------------------------------------------
    // VOLCADO DE INFORMACIÓN DE RED POR PUERTO SERIE AL ARRANQUE
    // ----------------------------------------------------------
    Serial.println();
    Serial.println("============================================");
    Serial.println("  PROXY MODBUS TCP v" + FIRMWARE_VERSION);
    Serial.println(String("  Marca    : ") + FW_MARKER);
    Serial.println("============================================");

    if (cfg.useEthernet) {
        uint8_t mac[6];
        esp_read_mac(mac, ESP_MAC_ETH);
        Serial.printf("  Interfaz : ETHERNET (LAN8720)\n");
        Serial.printf("  MAC      : %02X:%02X:%02X:%02X:%02X:%02X\n",
                      mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        if (!cfg.useDHCP) {
            Serial.print("  IP       : "); Serial.println(local_IP.toString());
            Serial.print("  Subnet   : "); Serial.println(subnet_IP.toString());
            Serial.print("  Gateway  : "); Serial.println(gateway_IP.toString());
        } else {
            Serial.println("  IP       : Esperando DHCP...");
        }
    } else {
        uint8_t mac[6];
        esp_wifi_get_mac(WIFI_IF_STA, mac);
        Serial.printf("  Interfaz : WIFI (STA)\n");
        Serial.printf("  SSID     : %s\n", cfg.wifiSSID);
        Serial.printf("  MAC      : %02X:%02X:%02X:%02X:%02X:%02X\n",
                      mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        uint32_t t0 = millis();
        while (WiFi.status() != WL_CONNECTED && millis() - t0 < 10000) delay(200);
        if (WiFi.status() == WL_CONNECTED) {
            Serial.print("  IP       : "); Serial.println(WiFi.localIP().toString());
            Serial.print("  Subnet   : "); Serial.println(WiFi.subnetMask().toString());
            Serial.print("  Gateway  : "); Serial.println(WiFi.gatewayIP().toString());
        } else {
            Serial.println("  IP       : Sin conexion WiFi todavia");
        }
    }
    Serial.print("  Destino  : ");
    Serial.print(cfg.modbusIP); Serial.print(":"); Serial.println(cfg.modbusPort);
    Serial.println("============================================");
    Serial.println();

    xTaskCreatePinnedToCore(taskModbusProxy, "TaskModbusProxy", 8192, NULL, 1, NULL, 0);
}

void loop() {
    ArduinoOTA.handle();

    if (otaInProgress) {
        delay(20);
        return;
    }

    bool networkUp = cfg.useEthernet ? (ETH.localIP() != IPAddress(0,0,0,0))
                                     : (WiFi.status() == WL_CONNECTED);
    checkFirmwareValidation(networkUp);

    checkButtons();
    handleNavigation();
    renderUI();

    webServer.handleClient();

    if (pendingShutdown) {
        delay(500);
        ejecutarApagado();
    }

    delay(20);
}

// ====================================================================
// BARRA DE NAVEGACIÓN COMPARTIDA
// ====================================================================
String buildNavBar(const String &activePage) {
    String nav = "<nav style='background:#1a1a2e;padding:10px 20px;display:flex;";
    nav += "gap:12px;align-items:center;border-bottom:2px solid #4da6ff;";
    nav += "position:sticky;top:0;z-index:999;flex-wrap:wrap;'>";
    nav += "<span style='color:#4da6ff;font-weight:700;font-size:15px;margin-right:10px;'>&#9641; PROXY MODBUS</span>";

    auto navLink = [&](const String &href, const String &label, const String &page) -> String {
        bool active = (activePage == page);
        String s = "<a href='" + href + "' style='color:";
        s += active ? "#000;background:#4da6ff;" : "#a0c4ff;background:transparent;";
        s += "padding:6px 14px;border-radius:5px;text-decoration:none;font-size:14px;font-weight:";
        s += active ? "700" : "500";
        s += ";border:1px solid ";
        s += active ? "#4da6ff" : "#2a3a5a";
        s += ";'>" + label + "</a>";
        return s;
    };

    nav += navLink("/",       L->nav_dashboard, "dashboard");
    nav += navLink("/log",    L->nav_log,       "log");
    nav += navLink("/config", L->nav_config,    "config");
    nav += navLink("/firmware", L->nav_firmware, "firmware");
    nav += "<span style='margin-left:auto;color:#4da6ff;font-size:12px;opacity:0.7;'>v" + FIRMWARE_VERSION + "</span>";
    nav += "</nav>";
    return nav;
}

// ====================================================================
// REBOOT: reinicia el ESP32 desde la web
// ====================================================================
void handleReboot() {
    String html = "<!DOCTYPE html><html lang='";
    html += L->html_lang;
    html += F("'><head><meta charset='UTF-8'>");
    html += F("<meta name='viewport' content='width=device-width,initial-scale=1.0'>");
    html += F("<meta http-equiv='refresh' content='8;url=/'>");
    html += "<title>";
    html += L->reboot_title;
    html += F("</title>");
    html += F("<style>body{background:#121212;color:#fff;font-family:sans-serif;");
    html += F("text-align:center;padding-top:12%;}h1{color:#17a2b8;}</style>");
    html += F("</head><body>");
    html += "<h1>";
    html += L->reboot_h1;
    html += "</h1><p>";
    html += L->reboot_msg;
    html += "</p><p style='color:#888;font-size:13px;'>";
    html += L->reboot_redirect;
    html += F("</p></body></html>");
    webServer.send(200, "text/html", html);
    delay(1000);
    ESP.restart();
}

// ====================================================================
// WIFI SCAN (modo proxy): devuelve JSON con redes visibles
// ====================================================================
void handleWifiScan() {
    int n = WiFi.scanNetworks(false, false);
    String json = "[";
    bool first = true;
    if (n > 0) {
        for (int i = 0; i < n; i++) {
            String ssid = WiFi.SSID(i);
            if (ssid.length() == 0) continue;
            if (!first) json += ",";
            first = false;
            ssid.replace("\\", "\\\\");
            ssid.replace("\"", "\\\"");
            json += "{\"ssid\":\"" + ssid + "\",\"rssi\":" + String(WiFi.RSSI(i));
            json += ",\"enc\":" + String(WiFi.encryptionType(i) != WIFI_AUTH_OPEN ? 1 : 0) + "}";
        }
    }
    json += "]";
    WiFi.scanDelete();
    webServer.sendHeader("Cache-Control", "no-cache");
    webServer.send(200, "application/json", json);
}

// ====================================================================
// FACTORY RESET: activa modo setup en el proximo arranque
// ====================================================================
void handleFactoryReset() {
    Preferences p;
    p.begin("proxycfg", false);
    p.putBool("runSetup", true);
    p.end();

    Serial.println("[CFG] Factory Reset solicitado. Reiniciando en modo Setup...");

    String html = "<!DOCTYPE html><html lang='";
    html += L->html_lang;
    html += "'><head><meta charset='UTF-8'>";
    html += "<meta name='viewport' content='width=device-width,initial-scale=1.0'>";
    html += "<style>body{background:#121212;color:#fff;font-family:sans-serif;";
    html += "text-align:center;padding-top:12%;}h1{color:#f39c12;}</style>";
    html += "</head><body><h1>";
    html += L->factory_h1;
    html += "</h1><p>";
    html += L->factory_msg;
    html += "</p><p style='color:#888;font-size:13px;'>";
    html += L->factory_hint_pre;
    html += FIRMWARE_VERSION;
    html += L->factory_hint_post;
    html += "</p></body></html>";

    webServer.send(200, "text/html", html);
    delay(1500);
    ESP.restart();
}

// ====================================================================
// PÁGINA WEB: CONFIGURACIÓN PERSISTENTE
// ====================================================================

// Escapa caracteres especiales HTML para valores de atributos de formulario
String htmlEscape(const char* s) {
    String out;
    for (size_t i = 0; s[i]; i++) {
        char c = s[i];
        if      (c == '&')  out += "&amp;";
        else if (c == '"')  out += "&quot;";
        else if (c == '<')  out += "&lt;";
        else if (c == '>')  out += "&gt;";
        else                out += c;
    }
    return out;
}

void handleWebConfig() {
    String html = "<!DOCTYPE html><html lang='";
    html += L->html_lang;
    html += "'><head><meta charset='UTF-8'>";
    html += "<meta name='viewport' content='width=device-width, initial-scale=1.0'>";
    html += "<title>";
    html += L->cfg_title;
    html += "</title><style>";
    html += F("*{box-sizing:border-box;}");
    html += F("body{background:#121212;color:#e0e0e0;font-family:'Segoe UI',sans-serif;margin:0;padding:0;}");
    html += F(".wrap{max-width:700px;margin:20px auto;padding:0 16px 40px;}");
    html += F("h1{color:#4da6ff;border-bottom:1px solid #333;padding-bottom:8px;margin-top:0;}");
    html += F("h3{color:#a0c4ff;border-bottom:1px solid #222;padding-bottom:6px;margin-top:28px;}");
    html += F(".form-group{margin-bottom:18px;}");
    html += F("label{display:block;font-size:13px;color:#aaa;margin-bottom:5px;font-weight:600;}");
    html += F("input[type=text],input[type=password],input[type=number],select");
    html += F("{width:100%;padding:9px 12px;background:#1e1e1e;border:1px solid #333;");
    html += F("color:#e0e0e0;border-radius:5px;font-size:14px;}");
    html += F("input:focus,select:focus{outline:none;border-color:#4da6ff;");
    html += F("box-shadow:0 0 0 2px rgba(77,166,255,0.2);}");
    html += F(".radio-group{display:flex;gap:20px;margin-top:4px;}");
    html += F(".radio-group label{display:flex;align-items:center;gap:6px;font-size:14px;");
    html += F("color:#e0e0e0;font-weight:400;cursor:pointer;}");
    html += F(".section-note{font-size:12px;color:#666;margin-top:4px;}");
    html += F(".btn-save{display:block;width:100%;padding:12px;background:#28a745;color:#fff;");
    html += F("border:none;border-radius:6px;font-size:16px;font-weight:700;cursor:pointer;margin-top:28px;}");
    html += F(".btn-save:hover{background:#1e8035;}");
    html += F(".warn{background:#3d2f00;border:1px solid #f39c12;color:#ffe082;");
    html += F("padding:12px 16px;border-radius:6px;margin-bottom:20px;font-size:14px;}");
    html += F(".btn-scan{padding:8px 16px;background:#17a2b8;color:#fff;border:none;");
    html += F("border-radius:5px;font-size:13px;font-weight:600;cursor:pointer;margin-bottom:8px;}");
    html += F(".btn-scan:disabled{opacity:.6;cursor:wait;}");
    html += F(".btn-scan:hover:not(:disabled){background:#138496;}");
    html += F("#netList{border-radius:5px;overflow:hidden;border:1px solid #2a2a2a;margin-bottom:10px;}");
    html += F("#netList:empty{display:none;}");
    html += F(".net-item{padding:9px 14px;background:#1a1a1a;border-bottom:1px solid #2a2a2a;");
    html += F("cursor:pointer;display:flex;align-items:center;gap:10px;}");
    html += F(".net-item:last-child{border-bottom:none;}");
    html += F(".net-item:hover,.net-item.sel{background:#1e3a5a;}");
    html += F(".net-sig{min-width:52px;letter-spacing:1px;}");
    html += F(".net-ssid{flex:1;font-size:14px;}");
    html += F(".net-dbm{font-size:11px;color:#666;white-space:nowrap;}");
    html += F(".scan-msg{padding:9px 14px;color:#888;font-size:13px;font-style:italic;}");
    html += F("</style></head><body>");
    html += buildNavBar("config");
    html += "<div class='wrap'><h1>";
    html += L->cfg_h1;
    html += "</h1><div class='warn'>";
    html += L->cfg_warn;
    html += "</div>";

    html += "<form method='POST' action='/config/save'>";

    // ---- SECCIÓN: INTERFAZ DE RED ----
    html += "<h3>";
    html += L->cfg_h3_net;
    html += "</h3><div class='form-group'><label>";
    html += L->cfg_conn_type;
    html += "</label><div class='radio-group'>";
    html += "<label><input type='radio' name='useEth' value='0'";
    html += (!cfg.useEthernet ? " checked" : "");
    html += "> ";
    html += L->cfg_wifi;
    html += "</label><label><input type='radio' name='useEth' value='1'";
    html += (cfg.useEthernet ? " checked" : "");
    html += "> ";
    html += L->cfg_ethernet;
    html += "</label></div></div>";

    html += "<div class='form-group'><label>";
    html += L->cfg_ip_assign;
    html += "</label><div class='radio-group'>";
    html += "<label><input type='radio' name='useDHCP' value='0'";
    html += (!cfg.useDHCP ? " checked" : "");
    html += "> ";
    html += L->cfg_static;
    html += "</label><label><input type='radio' name='useDHCP' value='1'";
    html += (cfg.useDHCP ? " checked" : "");
    html += "> ";
    html += L->cfg_dhcp;
    html += "</label></div></div>";

    html += "<div class='form-group'><label>";
    html += L->cfg_rotate;
    html += "</label><div class='radio-group'>";
    html += "<label><input type='radio' name='rotScr' value='0'";
    html += (!cfg.rotateScreen ? " checked" : "");
    html += "> ";
    html += L->cfg_rotate_no;
    html += "</label><label><input type='radio' name='rotScr' value='1'";
    html += (cfg.rotateScreen ? " checked" : "");
    html += "> ";
    html += L->cfg_rotate_yes;
    html += "</label></div></div>";

    // ---- SECCIÓN: CREDENCIALES WIFI ----
    html += "<h3>";
    html += L->cfg_h3_wifi;
    html += "</h3><p class='section-note'>";
    html += L->cfg_wifi_note;
    html += "</p><div class='form-group'><label>";
    html += L->cfg_available_nets;
    html += "</label><button type='button' class='btn-scan' id='scanBtn' onclick='doScan()'>";
    html += L->cfg_scan_btn;
    html += "</button><div id='netList'></div></div>";

    html += "<div class='form-group'><label for='wifiSSID'>";
    html += L->cfg_ssid;
    html += "</label><input type='text' id='wifiSSID' name='wifiSSID' maxlength='63' value='";
    html += htmlEscape(cfg.wifiSSID);
    html += "'></div>";

    html += "<div class='form-group'><label for='wifiPass'>";
    html += L->cfg_pass;
    html += "</label><input type='password' id='wifiPass' name='wifiPass' maxlength='63' value='";
    html += htmlEscape(cfg.wifiPass);
    html += "'></div>";

    // ---- SECCIÓN: DESTINO MODBUS ----
    html += "<h3>";
    html += L->cfg_h3_modbus;
    html += "</h3><div class='form-group'><label for='modbusIP'>";
    html += L->cfg_modbus_ip;
    html += "</label><input type='text' id='modbusIP' name='modbusIP' maxlength='15' value='";
    html += htmlEscape(cfg.modbusIP);
    html += "'></div>";

    html += "<div class='form-group'><label for='modbusPort'>";
    html += L->cfg_modbus_port;
    html += "</label><input type='number' id='modbusPort' name='modbusPort' min='1' max='65535' value='";
    html += String(cfg.modbusPort);
    html += "'></div>";

    // ---- SECCIÓN: DISPOSITIVO DESTINO / TEST DE ARRANQUE ----
    appendTargetConfigForm(html, "");

    // ---- SECCIÓN: RED ESTÁTICA ----
    html += "<h3>";
    html += L->cfg_h3_static;
    html += "</h3><p class='section-note'>";
    html += L->cfg_static_note;
    html += "</p>";

    html += "<div class='form-group'><label for='localIP'>";
    html += L->cfg_proxy_ip;
    html += "</label><input type='text' id='localIP' name='localIP' maxlength='15' value='";
    html += htmlEscape(cfg.localIP);
    html += "'></div>";

    html += "<div class='form-group'><label for='gw'>";
    html += L->cfg_gateway;
    html += "</label><input type='text' id='gw' name='gw' maxlength='15' value='";
    html += htmlEscape(cfg.gateway);
    html += "'></div>";

    html += "<div class='form-group'><label for='sn'>";
    html += L->cfg_subnet;
    html += "</label><input type='text' id='sn' name='sn' maxlength='15' value='";
    html += htmlEscape(cfg.subnet);
    html += "'></div>";

    html += "<div class='form-group'><label for='dns'>";
    html += L->cfg_dns;
    html += "</label><input type='text' id='dns' name='dns' maxlength='15' value='";
    html += htmlEscape(cfg.dns);
    html += "'></div>";

    // ---- SECCIÓN: OTA ----
    html += "<h3>";
    html += L->cfg_h3_ota;
    html += "</h3><div class='form-group'><label for='otaPass'>";
    html += L->cfg_ota_pass;
    html += "</label><input type='password' id='otaPass' name='otaPass' maxlength='31' value='";
    html += htmlEscape(cfg.otaPassword);
    html += "'></div>";

    // ---- SECCIÓN: IDIOMA ----
    html += "<h3>";
    html += L->cfg_h3_lang;
    html += "</h3><div class='form-group'><label for='lang'>Idioma / Language</label>";
    html += "<select id='lang' name='lang'>";
    html += "<option value='es'";
    html += (strncmp(cfg.lang, "es", 2) == 0 ? " selected" : "");
    html += ">Espa&ntilde;ol</option>";
    html += "<option value='en'";
    html += (strncmp(cfg.lang, "en", 2) == 0 ? " selected" : "");
    html += ">English</option>";
    html += "<option value='de'";
    html += (strncmp(cfg.lang, "de", 2) == 0 ? " selected" : "");
    html += ">Deutsch</option>";
    html += "</select></div>";

    html += "<button type='submit' class='btn-save'>";
    html += L->cfg_save_btn;
    html += "</button></form>";

    // ---- REBOOT ----
    html += F("<hr style='border:none;border-top:1px solid #333;margin:32px 0 20px;'>");
    html += F("<form method='POST' action='/reboot'>");
    html += "<button type='submit' style='display:block;width:100%;padding:11px;background:#17a2b8;";
    html += "color:#fff;border:none;border-radius:6px;font-size:15px;font-weight:700;cursor:pointer;'>";
    html += L->cfg_reboot_btn;
    html += "</button></form>";

    // ---- ZONA DE PELIGRO: Factory Reset ----
    html += F("<hr style='border:none;border-top:1px solid #333;margin:24px 0 24px;'>");
    html += "<h3 style='color:#dc3545;'>";
    html += L->cfg_danger_h3;
    html += "</h3><div class='warn'>";
    html += L->cfg_danger_desc_pre;
    html += FIRMWARE_VERSION;
    html += L->cfg_danger_desc_post;
    html += "</div><form method='POST' action='/factory-reset' onsubmit='return confirm(\"";
    html += L->cfg_factory_confirm;
    html += "\")'>";
    html += "<button type='submit' style='display:block;width:100%;padding:12px;background:#dc3545;";
    html += "color:#fff;border:none;border-radius:6px;font-size:15px;font-weight:700;cursor:pointer;'>";
    html += L->cfg_factory_btn;
    html += "</button></form>";

    // ---- JavaScript: scan WiFi ----
    html += "<script>";
    html += F("function sigBars(r){");
    html += F("var b=r>=-50?4:r>=-65?3:r>=-75?2:1;");
    html += F("var c=b>=3?'#28a745':b==2?'#f39c12':'#dc3545';");
    html += F("var s='';for(var i=0;i<4;i++)s+='<span style=\"color:'+(i<b?c:'#333')+'\">&#9646;</span>';");
    html += F("return s;}");
    html += F("function doScan(){");
    html += F("var btn=document.getElementById('scanBtn');");
    html += F("var lst=document.getElementById('netList');");
    html += "btn.disabled=true;btn.textContent='";
    html += L->cfg_js_scanning;
    html += "';lst.innerHTML='<div class=\"scan-msg\">";
    html += L->cfg_js_searching;
    html += "</div>';";
    html += F("fetch('/wifi-scan')");
    html += F(".then(function(r){if(!r.ok)throw new Error('HTTP '+r.status);return r.json();})");
    html += F(".then(function(nets){");
    html += F("lst.innerHTML='';");
    html += "if(!nets||!nets.length){lst.innerHTML='<div class=\"scan-msg\">";
    html += L->cfg_js_no_nets;
    html += "</div>';return;}";
    html += F("nets.forEach(function(n){");
    html += F("var d=document.createElement('div');d.className='net-item';");
    html += F("var lock=n.enc?'&#128274;':'&#128275;';");
    html += F("d.innerHTML='<span class=\"net-sig\">'+sigBars(n.rssi)+'</span>'");
    html += F("+'<span class=\"net-ssid\">'+n.ssid+'</span>'");
    html += F("+'<span>'+lock+'</span>'");
    html += F("+'<span class=\"net-dbm\">'+n.rssi+'&nbsp;dBm</span>';");
    html += F("(function(s){d.onclick=function(){");
    html += F("document.querySelectorAll('.net-item').forEach(function(x){x.classList.remove('sel');});");
    html += F("d.classList.add('sel');");
    html += F("document.getElementById('wifiSSID').value=s;");
    html += F("document.getElementById('wifiPass').focus();");
    html += F("};})(n.ssid);");
    html += F("lst.appendChild(d);});})");
    html += ".catch(function(e){lst.innerHTML='<div class=\"scan-msg\">";
    html += L->cfg_js_error;
    html += "'+e.message+'</div>';})";
    html += ".finally(function(){btn.disabled=false;btn.textContent='";
    html += L->cfg_scan_btn;
    html += "';});";
    html += "}";
    html += "</script>";

    html += "</div></body></html>";

    webServer.send(200, "text/html", html);
}

void handleWebConfigSave() {
    // Leer todos los campos POST y volcarlos en cfg
    cfg.useEthernet  = (webServer.arg("useEth")  == "1");
    cfg.useDHCP      = (webServer.arg("useDHCP") == "1");
    cfg.rotateScreen = (webServer.arg("rotScr")  == "1");

    String val;

    val = webServer.arg("wifiSSID"); val.trim();
    if (val.length() > 0) strncpy(cfg.wifiSSID, val.c_str(), sizeof(cfg.wifiSSID) - 1);

    // La contrasena puede estar vacia (redes abiertas)
    val = webServer.arg("wifiPass");
    strncpy(cfg.wifiPass, val.c_str(), sizeof(cfg.wifiPass) - 1);

    val = webServer.arg("modbusIP"); val.trim();
    if (val.length() > 0) strncpy(cfg.modbusIP, val.c_str(), sizeof(cfg.modbusIP) - 1);

    int port = webServer.arg("modbusPort").toInt();
    if (port > 0 && port <= 65535) cfg.modbusPort = (uint16_t)port;

    readTargetConfigArgs(webServer);

    val = webServer.arg("localIP"); val.trim();
    if (val.length() > 0) strncpy(cfg.localIP, val.c_str(), sizeof(cfg.localIP) - 1);

    val = webServer.arg("gw"); val.trim();
    if (val.length() > 0) strncpy(cfg.gateway, val.c_str(), sizeof(cfg.gateway) - 1);

    val = webServer.arg("sn"); val.trim();
    if (val.length() > 0) strncpy(cfg.subnet, val.c_str(), sizeof(cfg.subnet) - 1);

    val = webServer.arg("dns"); val.trim();
    if (val.length() > 0) strncpy(cfg.dns, val.c_str(), sizeof(cfg.dns) - 1);

    val = webServer.arg("otaPass"); val.trim();
    if (val.length() > 0) strncpy(cfg.otaPassword, val.c_str(), sizeof(cfg.otaPassword) - 1);

    val = webServer.arg("lang"); val.trim();
    if (val == "en" || val == "de" || val == "es") {
        strncpy(cfg.lang, val.c_str(), sizeof(cfg.lang) - 1);
        cfg.lang[sizeof(cfg.lang) - 1] = '\0';
        i18nInit(cfg.lang);
    }

    saveConfig();
    Serial.println("[CFG] Configuracion guardada en NVS. Reiniciando...");

    // Responder al navegador antes del reinicio
    String html = "<!DOCTYPE html><html lang='";
    html += L->html_lang;
    html += "'><head><meta charset='UTF-8'>";
    html += "<meta name='viewport' content='width=device-width, initial-scale=1.0'>";
    html += "<meta http-equiv='refresh' content='6;url=/'>"; // Redirige al dashboard tras 6s
    html += "<title>";
    html += L->cfg_saved_title;
    html += "</title><style>body{background:#121212;color:#fff;font-family:sans-serif;";
    html += "text-align:center;padding-top:15%;}h1{color:#28a745;}</style>";
    html += "</head><body><h1>";
    html += L->cfg_saved_h1;
    html += "</h1><p>";
    html += L->cfg_saved_msg;
    html += "</p><p style='color:#888;font-size:13px;'>";
    html += L->cfg_saved_redirect;
    html += "</p></body></html>";
    webServer.send(200, "text/html", html);

    delay(1500); // Tiempo para que el navegador reciba la respuesta
    ESP.restart();
}

// ====================================================================
// MOTOR DEL SERVIDOR WEB HTTP Y API
// ====================================================================
void handleWebRoot() {
    String html = "<!DOCTYPE html><html lang='";
    html += L->html_lang;
    html += "'><head><meta charset='UTF-8'>";
    html += "<meta name='viewport' content='width=device-width, initial-scale=1.0'>";
    html += F("<meta http-equiv='refresh' content='5'>");
    html += "<title>";
    html += L->dash_title;
    html += "</title><style>";
    html += F("*{box-sizing:border-box;}");
    html += F("body{background-color:#121212;color:#e0e0e0;font-family:'Segoe UI',Tahoma,Geneva,Verdana,sans-serif;margin:0;padding:0;}");
    html += F(".container{max-width:860px;margin:20px auto;background-color:#1e1e1e;padding:20px;border-radius:10px;box-shadow:0 4px 6px rgba(0,0,0,0.3);}");
    html += F("h1{color:#4da6ff;border-bottom:1px solid #333;padding-bottom:10px;margin-top:0;}");
    html += F("table{width:100%;border-collapse:collapse;margin-top:20px;margin-bottom:30px;}");
    html += F("th,td{border:1px solid #333;padding:12px;text-align:center;}");
    html += F("th{background-color:#2d2d2d;color:#4da6ff;}");
    html += F("tr:nth-child(even){background-color:#1a1a1a;}");
    html += F(".status{font-weight:bold;padding:5px 10px;border-radius:5px;}");
    html += F(".btn-danger{display:inline-block;background-color:#dc3545;color:white;padding:10px 20px;text-decoration:none;border-radius:5px;font-weight:bold;border:none;cursor:pointer;}");
    html += F(".btn-danger:hover{background-color:#c82333;}");
    html += F("code{background-color:#111;padding:4px 8px;border-radius:3px;font-family:monospace;font-size:14px;display:inline-block;word-break:break-all;}");
    html += F("</style></head><body>");
    html += buildNavBar("dashboard");

    html += "<div class='container'><h1>";
    html += L->dash_h1;
    html += "</h1>";

    String stateColor = "#888";
    String stateStr = "WAITING";
    if (currentBackendState == BK_STANDBY)      { stateStr = "STANDBY";    stateColor = "#f39c12"; }
    else if (currentBackendState == BK_CONNECTED)   { stateStr = "CONNECTED";  stateColor = "#28a745"; }
    else if (currentBackendState == BK_CON_ERR)     { stateStr = "CON-ERR";    stateColor = "#dc3545"; }
    else if (currentBackendState == BK_STARTUP_PING) { stateStr = "PINGING..."; stateColor = "#17a2b8"; }
    else if (currentBackendState == BK_PING_ERR)    { stateStr = "PING ERROR"; stateColor = "#dc3545"; }
    else if (currentBackendState == BK_PAUSED)      { stateStr = "PAUSED";     stateColor = "#6c757d"; }
    else if (currentBackendState == BK_SHUTDOWN)    { stateStr = L->dash_state_shutdown; stateColor = "#dc3545"; }

    int activeSockets = getActiveClientCount();
    int totalTracked = 0;
    for (int i = 0; i < MAX_TRACKED_IPS; i++) if (trackedClients[i].isUsed) totalTracked++;

    html += "<h3>";
    html += L->dash_h3_status;
    html += "</h3><p>";
    html += L->dash_tunnel;
    html += "<span class='status' style='background-color: " + stateColor + "; color: #fff;'>" + stateStr + "</span></p>";

    bool ocultarModelWeb = (currentBackendState == BK_PAUSED || currentBackendState == BK_PING_ERR || currentBackendState == BK_STARTUP_PING || currentBackendState == BK_SHUTDOWN);
    String displayModelWeb = ocultarModelWeb ? "" : emmaDeviceModel;
    html += "<p>";
    html += L->dash_device;
    html += "<strong>" + displayModelWeb + "</strong></p>";
    html += "<p>";
    html += L->dash_connections;
    html += "<strong>" + String(activeSockets) + " / " + String(MAX_CLIENTS) + "</strong></p>";

    if (checkEmmaStartup && currentBackendState != BK_SHUTDOWN) {
        html += "<h3>";
        html += L->dash_h3_debug;
        html += "</h3>";
        html += F("<div style='background-color: #252525; padding: 15px; border-radius: 5px; border-left: 5px solid #f39c12; margin-bottom: 25px;'>");
        html += "<p>";
        html += L->dash_attempts;
        html += "<strong>" + String(emmaDebugAttempts) + "</strong></p><p>";
        html += L->dash_phase;
        html += "<strong>" + emmaDebugStage + "</strong></p><p>";
        html += L->dash_sent;
        html += "<code style='color: #4da6ff;'>" + emmaDebugHexSent + "</code></p><p>";
        html += L->dash_recv;
        html += "<code style='color: #28a745;'>" + emmaDebugHexReceived + "</code></p><p>";
        html += L->dash_diag;
        html += "<strong style='color: #ff4d4d;'>" + emmaDebugError + "</strong></p></div>";
    }

    html += "<h3>";
    html += L->dash_h3_clients;
    html += "</h3><table><tr><th>";
    html += L->dash_col_ip;
    html += "</th><th>";
    html += L->dash_col_req;
    html += "</th><th>";
    html += L->dash_col_last;
    html += "</th></tr>";

    uint32_t currentUptime = millis() / 1000;
    if (totalTracked == 0) {
        html += "<tr><td colspan='3'>";
        html += L->dash_no_clients;
        html += "</td></tr>";
    } else {
        for (int i = 0; i < MAX_TRACKED_IPS; i++) {
            if (trackedClients[i].isUsed) {
                uint32_t elapsed = currentUptime - trackedClients[i].lastRequestTimestamp;
                char timeBuf[40];
                snprintf(timeBuf, sizeof(timeBuf), L->dash_time_ago_fmt, (unsigned long)elapsed);
                html += "<tr><td>" + trackedClients[i].ip.toString() + "</td>";
                html += "<td>" + String(trackedClients[i].requestCount) + "</td>";
                html += "<td>" + String(timeBuf) + "</td></tr>";
            }
        }
    }
    html += "</table>";

    if (currentBackendState != BK_SHUTDOWN) {
        html += "<a href='/apagar' class='btn-danger'>";
        html += L->dash_shutdown_btn;
        html += "</a>";
    } else {
        html += "<p style='color: #dc3545; font-weight: bold;'>";
        html += L->dash_passive_msg;
        html += "</p>";
    }
    html += "</div></body></html>";

    webServer.send(200, "text/html", html);
}

void handleWebShutdown() {
    String html = "<!DOCTYPE html><html lang='";
    html += L->html_lang;
    html += "'><head><meta charset='UTF-8'>";
    html += "<meta name='viewport' content='width=device-width, initial-scale=1.0'>";
    html += "<title>";
    html += L->shutdown_title;
    html += F("</title><style>*{box-sizing:border-box;}body{background-color:#121212;color:#fff;");
    html += F("font-family:sans-serif;margin:0;padding:0;}");
    html += F(".container{max-width:600px;margin:40px auto;text-align:center;");
    html += F("background:#1e1e1e;padding:30px;border-radius:10px;}</style>");
    html += F("</head><body>");
    html += buildNavBar("dashboard");
    html += "<div class='container'><h1 style='color:#dc3545;'>";
    html += L->shutdown_h1;
    html += "</h1><p>";
    html += L->shutdown_msg1;
    html += "</p><p>";
    html += L->shutdown_msg2;
    html += "</p></div></body></html>";

    webServer.send(200, "text/html", html);
    pendingShutdown = true;
}

void handleApiStatus() {
    String stateStr = "WAITING";
    if (currentBackendState == BK_STANDBY) stateStr = "STANDBY";
    else if (currentBackendState == BK_CONNECTED) stateStr = "CONNECTED";
    else if (currentBackendState == BK_CON_ERR) stateStr = "CON-ERR";
    else if (currentBackendState == BK_STARTUP_PING) stateStr = "PINGING";
    else if (currentBackendState == BK_PING_ERR) stateStr = "PING ERROR";
    else if (currentBackendState == BK_PAUSED) stateStr = "PAUSED";
    else if (currentBackendState == BK_SHUTDOWN) stateStr = "APAGADO";

    int activeSockets = getActiveClientCount();
    uint32_t currentUptime = millis() / 1000;

    String json = "{";
    json += "\"firmware_version\":\"" + FIRMWARE_VERSION + "\",";
    json += "\"uptime_seconds\":" + String(currentUptime) + ",";
    json += "\"backend_state\":\"" + stateStr + "\",";
    json += "\"device_model\":\"" + emmaDeviceModel + "\",";
    json += "\"target_profile\":\"" + String(TARGET_PROFILES[cfg.targetProfile].name) + "\",";
    json += "\"startup_check\":" + String(cfg.startupCheck ? "true" : "false") + ",";
    json += "\"test_unit_id\":" + String(cfg.testUnitId) + ",";
    json += "\"test_function\":" + String(cfg.testFunc) + ",";
    json += "\"test_register\":" + String(cfg.testRegister) + ",";
    json += "\"test_reg_count\":" + String(cfg.testRegCount) + ",";
    json += "\"active_clients\":" + String(activeSockets) + ",";
    json += "\"max_clients\":" + String(MAX_CLIENTS) + ",";
    json += "\"debug_attempts\":" + String(emmaDebugAttempts) + ",";
    json += "\"debug_stage\":\"" + emmaDebugStage + "\",";
    json += "\"debug_error\":\"" + emmaDebugError + "\"";
    json += "}";

    webServer.send(200, "application/json", json);
}

// ====================================================================
// PÁGINA WEB: LOG DE TRANSACCIONES MODBUS
// ====================================================================
/* void handleWebLog() {
    String html = "<!DOCTYPE html><html lang='";
    html += L->html_lang;
    html += "'><head><meta charset='UTF-8'>";
    html += "<meta name='viewport' content='width=device-width, initial-scale=1.0'>";
    html += "<meta http-equiv='refresh' content='30'>";
    html += "<title>";
    html += L->log_title;
    html += "</title>";
    html += "<style>";
    html += "*{box-sizing:border-box;}";
    html += "body{background:#121212;color:#e0e0e0;font-family:'Segoe UI',sans-serif;margin:0;padding:0;}";
    html += ".wrap{max-width:1400px;margin:20px auto;padding:0 12px;}";
    html += "h1{color:#4da6ff;border-bottom:1px solid #333;padding-bottom:8px;margin-top:0;}";
    html += ".toolbar{display:flex;align-items:center;gap:12px;margin-bottom:12px;flex-wrap:wrap;}";
    html += ".btn{display:inline-block;padding:7px 16px;border-radius:5px;text-decoration:none;";
    html += "font-size:13px;font-weight:600;cursor:pointer;border:none;}";
    html += ".btn-blue{background:#4da6ff;color:#000;}.btn-blue:hover{background:#3390ee;}";
    html += ".badge-ok{background:#155724;color:#a3e8b0;padding:3px 8px;border-radius:4px;";
    html += "font-size:12px;font-weight:700;}";
    html += ".badge-err{background:#4a1010;color:#f5b8b8;padding:3px 8px;border-radius:4px;";
    html += "font-size:12px;font-weight:700;}";
    html += ".badge-warn{background:#3d2f00;color:#ffe082;padding:3px 8px;border-radius:4px;";
    html += "font-size:12px;font-weight:700;}";
    html += "table{width:100%;border-collapse:collapse;font-size:12px;}";
    html += "th,td{border:1px solid #2a2a2a;padding:6px 8px;text-align:left;vertical-align:top;}";
    html += "th{background:#1a1a2e;color:#4da6ff;white-space:nowrap;position:sticky;top:50px;z-index:10;}";
    html += "tr:nth-child(even){background:#1a1a1a;}tr:hover{background:#1e2a3a;}";
    html += ".mono{font-family:monospace;font-size:11px;word-break:break-all;color:#a0ffa0;}";
    html += ".fc{font-family:monospace;font-weight:700;color:#ffd700;}";
    html += ".info{color:#888;font-size:13px;}";
    html += "</style></head><body>";
    html += buildNavBar("log");
    html += "<div class='wrap'><h1>";
    html += L->log_h1;
    html += "</h1>";

    // Toolbar
    html += "<div class='toolbar'>";
    if (xSemaphoreTake(txLogMutex, pdMS_TO_TICKS(100)) == pdTRUE) {
        html += "<span class='info'>";
        html += L->log_entries;
        html += "<strong>" + String(txLogCount) + " / " + String(MAX_TX_LOG) + "</strong></span>";
        xSemaphoreGive(txLogMutex);
    }
    html += "<a href='/log.csv' class='btn btn-blue'>";
    html += L->log_export_csv;
    html += "</a><span class='info' style='margin-left:auto;'>";
    html += L->log_autorefresh;
    html += "</span></div>";

    // Cabecera de tabla
    html += "<table><tr><th>";
    html += L->log_col_num;  html += "</th><th>";
    html += L->log_col_time; html += "</th><th>";
    html += L->log_col_src;  html += "</th><th>";
    html += L->log_col_dst;  html += "</th><th>";
    html += L->log_col_unit; html += "</th><th>";
    html += L->log_col_func; html += "</th><th>";
    html += L->log_col_reg;  html += "</th><th>";
    html += L->log_col_qty;  html += "</th><th>";
    html += L->log_col_req;  html += "</th><th>";
    html += L->log_col_resp; html += "</th><th>";
    html += L->log_col_exc;  html += "</th><th>";
    html += L->log_col_req_hex;  html += "</th><th>";
    html += L->log_col_resp_hex; html += "</th></tr>";

    if (xSemaphoreTake(txLogMutex, pdMS_TO_TICKS(200)) == pdTRUE) {
        if (txLogCount == 0) {
            html += "<tr><td colspan='13' style='text-align:center;color:#666;padding:20px;'>";
            html += L->log_no_entries;
            html += "</td></tr>";
        } else {
            // Iterar en orden cronológico inverso (más reciente primero)
            for (int n = 0; n < txLogCount; n++) {
                int idx = ((txLogHead - 1 - n) % MAX_TX_LOG + MAX_TX_LOG) % MAX_TX_LOG;
                const ModbusTransaction &t = txLog[idx];

                // Nombre legible de la función Modbus
                String funcStr;
                switch (t.funcCode) {
                    case 0x01: funcStr = "01 ReadCoils";   break;
                    case 0x02: funcStr = "02 ReadDI";      break;
                    case 0x03: funcStr = "03 ReadHR";      break;
                    case 0x04: funcStr = "04 ReadIR";      break;
                    case 0x05: funcStr = "05 WriteCoil";   break;
                    case 0x06: funcStr = "06 WriteReg";    break;
                    case 0x0F: funcStr = "15 WriteCoils";  break;
                    case 0x10: funcStr = "16 WriteRegs";   break;
                    default: {
                        char tmp[8];
                        snprintf(tmp, sizeof(tmp), "0x%02X", t.funcCode);
                        funcStr = String(tmp);
                    }
                }

                // Badges de estado
                String reqBadge = t.requestOk
                    ? "<span class='badge-ok'>OK</span>"
                    : "<span class='badge-err'>MALFORMED</span>";

                String resBadge;
                if (!t.responseOk) {
                    resBadge = "<span class='badge-err'>NO RESP</span>";
                } else if (t.errorCode != 0) {
                    char tmp[20];
                    snprintf(tmp, sizeof(tmp), "EXC 0x%02X", t.errorCode);
                    resBadge = "<span class='badge-warn'>" + String(tmp) + "</span>";
                } else {
                    resBadge = "<span class='badge-ok'>OK</span>";
                }

                String excStr;
                if (t.errorCode != 0) {
                    char tmp[8];
                    snprintf(tmp, sizeof(tmp), "0x%02X", t.errorCode);
                    excStr = "<span style='color:#f5b8b8;font-family:monospace;'>" + String(tmp) + "</span>";
                } else {
                    excStr = "<span style='color:#555;'>-</span>";
                }

                html += "<tr>";
                html += "<td style='color:#555;'>" + String(txLogCount - n) + "</td>";
                html += "<td>" + String(t.timestamp) + "s</td>";
                html += "<td>" + String(t.clientIP) + "</td>";
                html += "<td>" + String(t.destIP) + ":502</td>";
                html += "<td style='text-align:center;'>" + String(t.unitID) + "</td>";
                html += "<td class='fc'>" + funcStr + "</td>";
                html += "<td style='text-align:center;font-family:monospace;'>" + String(t.regAddress) + "</td>";
                html += "<td style='text-align:center;'>" + String(t.regCount) + "</td>";
                html += "<td style='text-align:center;'>" + reqBadge + "</td>";
                html += "<td style='text-align:center;'>" + resBadge + "</td>";
                html += "<td style='text-align:center;'>" + excStr + "</td>";
                html += "<td class='mono'>" + String(t.reqHex) + "</td>";
                html += "<td class='mono'>" + String(t.resHex) + "</td>";
                html += "</tr>";
            }
        }
        xSemaphoreGive(txLogMutex);
    } else {
        html += "<tr><td colspan='13' style='text-align:center;color:#f5b8b8;'>";
        html += L->log_mutex_err;
        html += "</td></tr>";
    }

    html += "</table></div></body></html>";
    webServer.send(200, "text/html", html);
}

// Exportación del log en formato CSV
void handleWebLogCsv() {
    String csv = "#,Tiempo_s,Origen,Destino,UnitID,FuncCode,Registro,Cantidad,";
    csv += "RequestOK,ResponseOK,ExcCode,BytesRequest,BytesResponse\r\n";

    if (xSemaphoreTake(txLogMutex, pdMS_TO_TICKS(300)) == pdTRUE) {
        for (int n = 0; n < txLogCount; n++) {
            int idx = ((txLogHead - 1 - n) % MAX_TX_LOG + MAX_TX_LOG) % MAX_TX_LOG;
            const ModbusTransaction &t = txLog[idx];

            char fcHex[8];
            snprintf(fcHex, sizeof(fcHex), "0x%02X", t.funcCode);

            String resStatus;
            if (!t.responseOk) resStatus = "NO_RESP";
            else if (t.errorCode != 0) {
                char tmp[10]; snprintf(tmp, sizeof(tmp), "EXC_0x%02X", t.errorCode);
                resStatus = String(tmp);
            } else resStatus = "OK";

            char excHex[8];
            if (t.errorCode) snprintf(excHex, sizeof(excHex), "0x%02X", t.errorCode);
            else              snprintf(excHex, sizeof(excHex), "-");

            csv += String(txLogCount - n) + ",";
            csv += String(t.timestamp) + ",";
            csv += String(t.clientIP) + ",";
            csv += String(t.destIP)   + ":502,";
            csv += String(t.unitID)   + ",";
            csv += String(fcHex)      + ",";
            csv += String(t.regAddress) + ",";
            csv += String(t.regCount)   + ",";
            csv += (t.requestOk ? "OK" : "MALFORMED") + String(",");
            csv += resStatus + ",";
            csv += String(excHex) + ",";
            csv += "\"" + String(t.reqHex) + "\",";
            csv += "\"" + String(t.resHex) + "\"";
            csv += "\r\n";
        }
        xSemaphoreGive(txLogMutex);
    }

    webServer.sendHeader("Content-Disposition", "attachment; filename=modbus_log.csv");
    webServer.send(200, "text/csv", csv);
}
 */

static const int LOG_PER_PAGE = 25;
static ModbusTransaction logPageBuf[LOG_PER_PAGE];   // solo lo usa el hilo del WebServer

// Indice real en el buffer circular para la fila n (0 = la mas reciente)
static inline int logIndex(int head, int n) {
    return ((head - 1 - n) % MAX_TX_LOG + MAX_TX_LOG) % MAX_TX_LOG;
}

// Anade al String 'out' una fila <tr> (mismo aspecto que antes)
static void appendLogRow(String &out, const ModbusTransaction &t, int num) {
    String funcStr;
    switch (t.funcCode) {
        case 0x01: funcStr = "01 ReadCoils";   break;
        case 0x02: funcStr = "02 ReadDI";      break;
        case 0x03: funcStr = "03 ReadHR";      break;
        case 0x04: funcStr = "04 ReadIR";      break;
        case 0x05: funcStr = "05 WriteCoil";   break;
        case 0x06: funcStr = "06 WriteReg";    break;
        case 0x0F: funcStr = "15 WriteCoils";  break;
        case 0x10: funcStr = "16 WriteRegs";   break;
        default: {
            char tmp[8];
            snprintf(tmp, sizeof(tmp), "0x%02X", t.funcCode);
            funcStr = String(tmp);
        }
    }

    String reqBadge = t.requestOk
        ? "<span class='badge-ok'>OK</span>"
        : "<span class='badge-err'>MALFORMED</span>";

    String resBadge;
    if (!t.responseOk) {
        resBadge = "<span class='badge-err'>NO RESP</span>";
    } else if (t.errorCode != 0) {
        char tmp[20];
        snprintf(tmp, sizeof(tmp), "EXC 0x%02X", t.errorCode);
        resBadge = "<span class='badge-warn'>" + String(tmp) + "</span>";
    } else {
        resBadge = "<span class='badge-ok'>OK</span>";
    }

    String excStr;
    if (t.errorCode != 0) {
        char tmp[8];
        snprintf(tmp, sizeof(tmp), "0x%02X", t.errorCode);
        excStr = "<span style='color:#f5b8b8;font-family:monospace;'>" + String(tmp) + "</span>";
    } else {
        excStr = "<span style='color:#555;'>-</span>";
    }

    out += "<tr>";
    out += "<td style='color:#555;'>" + String(num) + "</td>";
    out += "<td>" + String(t.timestamp) + "s</td>";
    out += "<td>" + String(t.clientIP) + "</td>";
    out += "<td>" + String(t.destIP) + ":502</td>";
    out += "<td style='text-align:center;'>" + String(t.unitID) + "</td>";
    out += "<td class='fc'>" + funcStr + "</td>";
    out += "<td style='text-align:center;font-family:monospace;'>" + String(t.regAddress) + "</td>";
    out += "<td style='text-align:center;'>" + String(t.regCount) + "</td>";
    out += "<td style='text-align:center;'>" + reqBadge + "</td>";
    out += "<td style='text-align:center;'>" + resBadge + "</td>";
    out += "<td style='text-align:center;'>" + excStr + "</td>";
    out += "<td class='mono'>" + String(t.reqHex) + "</td>";
    out += "<td class='mono'>" + String(t.resHex) + "</td>";
    out += "</tr>";
}

// Barra de navegacion « 1 / N »
static void sendLogNav(int page, int pages) {
    String nav = "<div style='text-align:center;margin:10px 0;'>";
    if (page > 0)
        nav += "<a href='/log?p=" + String(page - 1) + "' class='btn btn-blue'>&laquo;</a> ";
    nav += "<span class='info'>" + String(page + 1) + " / " + String(pages) + "</span> ";
    if (page < pages - 1)
        nav += "<a href='/log?p=" + String(page + 1) + "' class='btn btn-blue'>&raquo;</a>";
    nav += "</div>";
    webServer.sendContent(nav);
}

void handleWebLog() {
    // ---- 1. Copiar SOLO la pagina pedida bajo el mutex ----
    int page  = webServer.hasArg("p") ? webServer.arg("p").toInt() : 0;
    int total = 0, pages = 1, from = 0, n = 0;
    bool ok = false;

    if (xSemaphoreTake(txLogMutex, pdMS_TO_TICKS(200)) == pdTRUE) {
        ok    = true;
        total = txLogCount;
        int head = txLogHead;
        pages = max(1, (total + LOG_PER_PAGE - 1) / LOG_PER_PAGE);
        page  = constrain(page, 0, pages - 1);
        from  = page * LOG_PER_PAGE;
        n     = min(LOG_PER_PAGE, max(0, total - from));
        for (int i = 0; i < n; i++) logPageBuf[i] = txLog[logIndex(head, from + i)];
        xSemaphoreGive(txLogMutex);
    }

    // ---- 2. Enviar la respuesta por trozos (sin String gigante) ----
    webServer.setContentLength(CONTENT_LENGTH_UNKNOWN);
    webServer.send(200, "text/html", "");

    String html;
    html.reserve(3200);
    html  = "<!DOCTYPE html><html lang='";
    html += L->html_lang;
    html += "'><head><meta charset='UTF-8'>";
    html += "<meta name='viewport' content='width=device-width, initial-scale=1.0'>";
    html += "<meta http-equiv='refresh' content='30'>";
    html += "<title>";
    html += L->log_title;
    html += "</title>";
    html += "<style>";
    html += "*{box-sizing:border-box;}";
    html += "body{background:#121212;color:#e0e0e0;font-family:'Segoe UI',sans-serif;margin:0;padding:0;}";
    html += ".wrap{max-width:1400px;margin:20px auto;padding:0 12px;}";
    html += "h1{color:#4da6ff;border-bottom:1px solid #333;padding-bottom:8px;margin-top:0;}";
    html += ".toolbar{display:flex;align-items:center;gap:12px;margin-bottom:12px;flex-wrap:wrap;}";
    html += ".btn{display:inline-block;padding:7px 16px;border-radius:5px;text-decoration:none;";
    html += "font-size:13px;font-weight:600;cursor:pointer;border:none;}";
    html += ".btn-blue{background:#4da6ff;color:#000;}.btn-blue:hover{background:#3390ee;}";
    html += ".badge-ok{background:#155724;color:#a3e8b0;padding:3px 8px;border-radius:4px;";
    html += "font-size:12px;font-weight:700;}";
    html += ".badge-err{background:#4a1010;color:#f5b8b8;padding:3px 8px;border-radius:4px;";
    html += "font-size:12px;font-weight:700;}";
    html += ".badge-warn{background:#3d2f00;color:#ffe082;padding:3px 8px;border-radius:4px;";
    html += "font-size:12px;font-weight:700;}";
    html += "table{width:100%;border-collapse:collapse;font-size:12px;}";
    html += "th,td{border:1px solid #2a2a2a;padding:6px 8px;text-align:left;vertical-align:top;}";
    html += "th{background:#1a1a2e;color:#4da6ff;white-space:nowrap;position:sticky;top:50px;z-index:10;}";
    html += "tr:nth-child(even){background:#1a1a1a;}tr:hover{background:#1e2a3a;}";
    html += ".mono{font-family:monospace;font-size:11px;word-break:break-all;color:#a0ffa0;}";
    html += ".fc{font-family:monospace;font-weight:700;color:#ffd700;}";
    html += ".info{color:#888;font-size:13px;}";
    html += "</style></head><body>";
    html += buildNavBar("log");
    html += "<div class='wrap'><h1>";
    html += L->log_h1;
    html += "</h1>";
    webServer.sendContent(html);
    html = "";

    // Toolbar
    html += "<div class='toolbar'>";
    if (ok) {
        html += "<span class='info'>";
        html += L->log_entries;
        html += "<strong>" + String(total) + " / " + String(MAX_TX_LOG) + "</strong></span>";
    }
    html += "<a href='/log.csv' class='btn btn-blue'>";
    html += L->log_export_csv;
    html += "</a><span class='info' style='margin-left:auto;'>";
    html += L->log_autorefresh;
    html += "</span></div>";
    webServer.sendContent(html);
    html = "";

    if (ok && pages > 1) sendLogNav(page, pages);

    // Cabecera de tabla
    html += "<table><tr><th>";
    html += L->log_col_num;  html += "</th><th>";
    html += L->log_col_time; html += "</th><th>";
    html += L->log_col_src;  html += "</th><th>";
    html += L->log_col_dst;  html += "</th><th>";
    html += L->log_col_unit; html += "</th><th>";
    html += L->log_col_func; html += "</th><th>";
    html += L->log_col_reg;  html += "</th><th>";
    html += L->log_col_qty;  html += "</th><th>";
    html += L->log_col_req;  html += "</th><th>";
    html += L->log_col_resp; html += "</th><th>";
    html += L->log_col_exc;  html += "</th><th>";
    html += L->log_col_req_hex;  html += "</th><th>";
    html += L->log_col_resp_hex; html += "</th></tr>";

    // Filas (se envian cada ~1,2 KB)
    if (!ok) {
        html += "<tr><td colspan='13' style='text-align:center;color:#f5b8b8;'>";
        html += L->log_mutex_err;
        html += "</td></tr>";
    } else if (total == 0) {
        html += "<tr><td colspan='13' style='text-align:center;color:#666;padding:20px;'>";
        html += L->log_no_entries;
        html += "</td></tr>";
    } else {
        for (int i = 0; i < n; i++) {
            appendLogRow(html, logPageBuf[i], total - (from + i));
            if (html.length() > 1200) {
                webServer.sendContent(html);
                html = "";
            }
        }
    }
    html += "</table>";
    webServer.sendContent(html);
    html = "";

    if (ok && pages > 1) sendLogNav(page, pages);

    webServer.sendContent("</div></body></html>");
    webServer.sendContent("");   // cierra la respuesta chunked
}

// Exportacion del log en CSV (todo el buffer, en streaming por bloques)
void handleWebLogCsv() {
    // Foto del estado: asi las filas no se desplazan mientras se exporta
    int total = 0, head = 0;
    if (xSemaphoreTake(txLogMutex, pdMS_TO_TICKS(300)) == pdTRUE) {
        total = txLogCount;
        head  = txLogHead;
        xSemaphoreGive(txLogMutex);
    }

    webServer.sendHeader("Content-Disposition", "attachment; filename=modbus_log.csv");
    webServer.setContentLength(CONTENT_LENGTH_UNKNOWN);
    webServer.send(200, "text/csv", "");

    String csv;
    csv.reserve(LOG_PER_PAGE * 330 + 200);
    csv  = "#,Tiempo_s,Origen,Destino,UnitID,FuncCode,Registro,Cantidad,";
    csv += "RequestOK,ResponseOK,ExcCode,BytesRequest,BytesResponse\r\n";

    for (int from = 0; from < total; from += LOG_PER_PAGE) {
        int cnt = min(LOG_PER_PAGE, total - from);

        // Copiar un bloque bajo el mutex y soltarlo antes de enviar
        if (xSemaphoreTake(txLogMutex, pdMS_TO_TICKS(300)) != pdTRUE) break;
        for (int i = 0; i < cnt; i++) logPageBuf[i] = txLog[logIndex(head, from + i)];
        xSemaphoreGive(txLogMutex);

        for (int i = 0; i < cnt; i++) {
            const ModbusTransaction &t = logPageBuf[i];

            char fcHex[8];
            snprintf(fcHex, sizeof(fcHex), "0x%02X", t.funcCode);

            String resStatus;
            if (!t.responseOk) resStatus = "NO_RESP";
            else if (t.errorCode != 0) {
                char tmp[10]; snprintf(tmp, sizeof(tmp), "EXC_0x%02X", t.errorCode);
                resStatus = String(tmp);
            } else resStatus = "OK";

            char excHex[8];
            if (t.errorCode) snprintf(excHex, sizeof(excHex), "0x%02X", t.errorCode);
            else             snprintf(excHex, sizeof(excHex), "-");

            csv += String(total - (from + i)) + ",";
            csv += String(t.timestamp) + ",";
            csv += String(t.clientIP) + ",";
            csv += String(t.destIP)   + ":502,";
            csv += String(t.unitID)   + ",";
            csv += String(fcHex)      + ",";
            csv += String(t.regAddress) + ",";
            csv += String(t.regCount)   + ",";
            csv += (t.requestOk ? "OK" : "MALFORMED") + String(",");
            csv += resStatus + ",";
            csv += String(excHex) + ",";
            csv += "\"" + String(t.reqHex) + "\",";
            csv += "\"" + String(t.resHex) + "\"";
            csv += "\r\n";
        }
        webServer.sendContent(csv);
        csv = "";
    }
    webServer.sendContent("");   // cierra la respuesta chunked
}


// ====================================================================
// FUNCIONES DE BAJO NIVEL DE RED
// ====================================================================
bool readExact(WiFiClient &client, uint8_t* buffer, size_t length, uint32_t timeoutMs) {
    size_t bytesRead = 0;
    uint32_t startMs = millis();

    while (bytesRead < length) {
        if (!client.connected()) return false;

        if (client.available()) {
            int r = client.read(buffer + bytesRead, length - bytesRead);
            if (r > 0) {
                bytesRead += r;
                startMs = millis();
            } else if (r < 0) {
                return false;
            }
        }
        if (millis() - startMs > timeoutMs) {
            return false;
        }
        delay(1);
    }
    return true;
}

void updateClientStats(IPAddress ip) {
    for (int i = 0; i < MAX_TRACKED_IPS; i++) {
        if (trackedClients[i].isUsed && trackedClients[i].ip == ip) {
            trackedClients[i].requestCount++;
            trackedClients[i].lastRequestTimestamp = millis() / 1000;
            return;
        }
    }
    for (int i = 0; i < MAX_TRACKED_IPS; i++) {
        if (!trackedClients[i].isUsed) {
            trackedClients[i].ip = ip;
            trackedClients[i].requestCount = 1;
            trackedClients[i].lastRequestTimestamp = millis() / 1000;
            trackedClients[i].isUsed = true;
            return;
        }
    }
}

int getActiveClientCount() {
    int count = 0;
    for (int i = 0; i < MAX_CLIENTS; i++) if (clients[i] && clients[i].connected()) count++;
    return count;
}

void taskModbusProxy(void *parameter) {
    proxyServer.begin();
    while (true) {
        if (currentBackendState == BK_SHUTDOWN) {
            delay(100);
            continue;
        }

        if (otaInProgress) {
            delay(100);
            continue;
        }

        if (isPaused) {
            if (backendClient.connected()) backendClient.stop();
            if (proxyServer.hasClient()) proxyServer.available().stop();
            currentBackendState = BK_PAUSED;
            delay(100);
            continue;
        }

        bool tieneNetActiva = false;
        if (cfg.useEthernet) {
            if (ETH.localIP() != IPAddress(0,0,0,0)) tieneNetActiva = true;
        } else {
            if (WiFi.status() == WL_CONNECTED) tieneNetActiva = true;
        }

        // --- PUERTA DE PEAJE 1: PING DE INICIO ---
        if (!pingSuccess && tieneNetActiva) {
            if (millis() - lastPingTime >= pingRetryInterval || lastPingTime == 0) {
                currentBackendState = BK_STARTUP_PING;
                pingCountdown = 0;
                bool exito = Ping.ping(targetModbusIP, 2);

                if (exito) {
                    pingSuccess = true;
                    currentBackendState = BK_WAITING;
                } else {
                    lastPingTime = millis();
                    currentBackendState = BK_PING_ERR;
                }
            } else {
                pingCountdown = (pingRetryInterval - (millis() - lastPingTime)) / 1000;
                currentBackendState = BK_PING_ERR;
            }

            if (!pingSuccess) {
                if (proxyServer.hasClient()) proxyServer.available().stop();
                delay(100);
                continue;
            }
        }

        // --- PUERTA DE PEAJE 2: COMPROBACIÓN ATÓMICA L4/L7 ---
        if (checkEmmaStartup && tieneNetActiva) {
            if (millis() - lastEmmaCheckTime >= 10000 || lastEmmaCheckTime == 0) {
                lastEmmaCheckTime = millis();

                emmaDebugAttempts++;
                emmaDebugStage = "Abriendo Socket TCP hacia " + targetModbusIP.toString() + ":" + String(cfg.modbusPort) + "...";
                emmaDebugHexSent = "-";
                emmaDebugHexReceived = "-";
                emmaDebugError = "En curso...";

                if (xSemaphoreTake(backendMutex, pdMS_TO_TICKS(3000)) == pdTRUE) {
                    if (backendClient.connected()) backendClient.stop();

                    if (backendClient.connect(targetModbusIP, cfg.modbusPort)) {
                        emmaDebugStage = "Conectado TCP con éxito. Inyectando Query Modbus...";

                        // Unit ID y registro configurables (perfil de destino, ver cabecera)
                        uint8_t reqFrame[12];
                        buildTestRequest(cfg.testUnitId, reqFrame);
                        char reqHex[40];
                        bytesToHexStr(reqFrame, 12, reqHex, sizeof(reqHex));
                        emmaDebugHexSent = reqHex;
                        backendClient.write(reqFrame, 12);

                        emmaDebugStage = "Trama enviada. Esperando cabecera MBAP (7 bytes) de la EMMA...";
                        uint8_t resMbap[7];
                        if (readExact(backendClient, resMbap, 7, 500)) {
                            emmaDebugHexReceived = "";
                            for(int h=0; h<7; h++) {
                                if(resMbap[h] < 0x10) emmaDebugHexReceived += "0";
                                emmaDebugHexReceived += String(resMbap[h], HEX) + " ";
                            }
                            emmaDebugHexReceived.toUpperCase();

                            uint16_t rLen = (resMbap[4] << 8) | resMbap[5];
                            if (rLen >= 3 && rLen < 260) {
                                uint16_t pduLen = rLen - 1;
                                uint8_t* resPdu = new uint8_t[pduLen];

                                emmaDebugStage = "MBAP correcto. Leyendo cuerpo de datos PDU (" + String(pduLen) + " bytes)...";
                                if (readExact(backendClient, resPdu, pduLen, 1000)) {
                                    for(int h=0; h<pduLen; h++) {
                                        if(resPdu[h] < 0x10) emmaDebugHexReceived += "0";
                                        emmaDebugHexReceived += String(resPdu[h], HEX) + " ";
                                    }
                                    emmaDebugHexReceived.toUpperCase();

                                    if (isTestReply(resPdu[0])) {
                                        String cleanStr = testReplyLabel(resPdu, pduLen);

                                        // --- CIRUGÍA ESTÉTICA: Cortar en el primer espacio ---
                                        int posEspacio = cleanStr.indexOf(' ');
                                        if (posEspacio > 0) {
                                            cleanStr = cleanStr.substring(0, posEspacio); // Corta el texto
                                        }
                                        // -----------------------------------------------------

                                        emmaDeviceModel = cleanStr;
                                        checkEmmaStartup = false;
                                        currentBackendState = BK_WAITING;
                                        emmaDebugError = "Ninguno (¡Éxito absoluto!)";
                                        emmaDebugStage = "Completado. Pasarela liberada para Home Assistant.";

                                    } else if (isTestException(resPdu[0])) {
                                        emmaDeviceModel = "SmartHEMS (Forzado por Excepcion)";
                                        checkEmmaStartup = false;
                                        currentBackendState = BK_WAITING;
                                        emmaDebugError = "Ninguno (Superado por respuesta de Excepción Modbus legítima)";
                                        emmaDebugStage = "Completado. Pasarela liberada por respuesta de error viga.";
                                    } else {
                                        String codeHex = String(resPdu[0], HEX);
                                        codeHex.toUpperCase();
                                        emmaDebugError = "Error: Código de función inesperado devuelto por EMMA (0x" + codeHex + ")";
                                    }
                                } else {
                                    emmaDebugError = "Error: Timeout esperando el cuerpo PDU de la EMMA (Puerto abierto pero no completó los bytes)";
                                }
                                delete[] resPdu;
                            } else {
                                emmaDebugError = "Error: Cabecera MBAP corrupta, longitud declarada errónea (" + String(rLen) + " bytes)";
                            }
                        } else {
                            emmaDebugError = "Error: Timeout esperando MBAP (La EMMA aceptó la conexión TCP pero se quedó muda, no mandó bytes)";
                        }
                        backendClient.stop();
                    } else {
                        currentBackendState = BK_CON_ERR;
                        emmaDebugError = "Error: Conexión TCP Rechazada/Timeout (La EMMA sigue con el puerto 502 congelado o su firewall nos está tirando el socket)";
                        emmaDebugStage = "Fallo de conexión en Capa 4 (TCP)";
                    }
                    xSemaphoreGive(backendMutex);
                } else {
                    emmaDebugError = "Error: Semáforo del sistema ocupado.";
                }
            }

            if (checkEmmaStartup) {
                if (proxyServer.hasClient()) proxyServer.available().stop();
                delay(100);
                continue;
            }
        }

        // 1. Aceptar nuevos clientes entrantes (Home Assistant)
        if (proxyServer.hasClient()) {
            WiFiClient newClient = proxyServer.available();
            bool slotFound = false;
            for (int i = 0; i < MAX_CLIENTS; i++) {
                if (!clients[i] || !clients[i].connected()) {
                    clients[i] = newClient;
                    updateClientStats(newClient.remoteIP());
                    slotFound = true;
                    break;
                }
            }
            if (!slotFound) newClient.stop();
        }

        // 2. Enrutador Modbus - Anti-fragmentación bidireccional + Log de transacciones
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (clients[i] && clients[i].connected()) {
                if (clients[i].available() >= 7) {

                    // ---- REQUEST: leer MBAP completo (7 bytes) ----
                    uint8_t mbap[7];
                    bool reqMbapOk = readExact(clients[i], mbap, 7, 500);

                    // Preparar entrada de log para esta transacción
                    ModbusTransaction txEntry;
                    memset(&txEntry, 0, sizeof(txEntry));
                    txEntry.timestamp  = millis() / 1000;
                    txEntry.requestOk  = false;
                    txEntry.responseOk = false;
                    txEntry.errorCode  = 0;
                    strncpy(txEntry.clientIP, clients[i].remoteIP().toString().c_str(), 15);
                    strncpy(txEntry.destIP,   targetModbusIP.toString().c_str(), 15);

                    if (reqMbapOk) {
                        uint16_t remainingLength = (mbap[4] << 8) | mbap[5];
                        bool reqLenOk = (remainingLength > 0 && remainingLength < 260);

                        if (reqLenOk) {
                            uint16_t pduLen = remainingLength - 1;
                            uint8_t* pdu    = new uint8_t[pduLen];

                            // ---- REQUEST: leer PDU completa (anti-fragmentación) ----
                            if (readExact(clients[i], pdu, pduLen, 500)) {
                                // Extraer metadatos Modbus de la request
                                txEntry.requestOk  = true;
                                txEntry.unitID     = mbap[6];
                                txEntry.funcCode   = (pduLen >= 1) ? pdu[0] : 0;
                                txEntry.regAddress = (pduLen >= 3) ? ((uint16_t)(pdu[1] << 8) | pdu[2]) : 0;
                                txEntry.regCount   = (pduLen >= 5) ? ((uint16_t)(pdu[3] << 8) | pdu[4]) : 0;

                                // Ensamblar trama request completa (atómica)
                                uint16_t totalReqLen = 7 + pduLen;
                                uint8_t* totalReq    = new uint8_t[totalReqLen];
                                memcpy(totalReq,     mbap, 7);
                                memcpy(totalReq + 7, pdu,  pduLen);
                                bytesToHexStr(totalReq, totalReqLen, txEntry.reqHex, sizeof(txEntry.reqHex));

                                updateClientStats(clients[i].remoteIP());

                                if (xSemaphoreTake(backendMutex, pdMS_TO_TICKS(2500)) == pdTRUE) {
                                    // ---- RECONEXION AL BACKEND si es necesario ----
                                    if (!backendClient.connected()) {
                                        if (millis() - lastBackendConnectAttempt >= RECONNECT_DELAY
                                            || lastBackendConnectAttempt == 0) {
                                            lastBackendConnectAttempt = millis();
                                            if (backendClient.connect(targetModbusIP, cfg.modbusPort)) {
                                                currentBackendState = BK_CONNECTED;
                                            } else {
                                                currentBackendState = BK_CON_ERR;
                                            }
                                        }
                                    }

                                    if (backendClient.connected()) {
                                        // ---- ENVIO AL BACKEND: trama atómica completa ----
                                        backendClient.write(totalReq, totalReqLen);

                                        // ---- RESPUESTA BACKEND: leer MBAP (7 bytes) ----
                                        uint8_t resMbap[7];
                                        if (readExact(backendClient, resMbap, 7, 1000)) {
                                            uint16_t resRemLen = (resMbap[4] << 8) | resMbap[5];

                                            // Validar longitud MBAP respuesta
                                            if (resRemLen > 0 && resRemLen < 260) {
                                                uint16_t resPduLen = resRemLen - 1;
                                                uint8_t* resPdu    = new uint8_t[resPduLen];

                                                // ---- RESPUESTA BACKEND: leer PDU completa (anti-fragmentación) ----
                                                if (readExact(backendClient, resPdu, resPduLen, 1000)) {
                                                    txEntry.responseOk = true;

                                                    // Detectar excepción Modbus (bit 7 del funcCode activo)
                                                    if (resPduLen >= 2 && (resPdu[0] & 0x80)) {
                                                        txEntry.errorCode = resPdu[1];
                                                    }

                                                    // Ensamblar trama respuesta completa (atómica)
                                                    uint16_t totalResLen = 7 + resPduLen;
                                                    uint8_t* totalRes    = new uint8_t[totalResLen];
                                                    memcpy(totalRes,     resMbap, 7);
                                                    memcpy(totalRes + 7, resPdu,  resPduLen);
                                                    bytesToHexStr(totalRes, totalResLen, txEntry.resHex, sizeof(txEntry.resHex));

                                                    // ---- REENVIO AL CLIENTE: trama atómica completa ----
                                                    clients[i].write(totalRes, totalResLen);
                                                    delete[] totalRes;
                                                } else {
                                                    // Timeout leyendo PDU de respuesta del backend
                                                    txEntry.responseOk = false;
                                                    backendClient.stop();
                                                    currentBackendState = BK_STANDBY;
                                                }
                                                delete[] resPdu;
                                            } else {
                                                // MBAP de respuesta inválido
                                                txEntry.responseOk = false;
                                                backendClient.stop();
                                                currentBackendState = BK_STANDBY;
                                            }
                                        } else {
                                            // Timeout esperando MBAP de respuesta del backend
                                            txEntry.responseOk = false;
                                            backendClient.stop();
                                            currentBackendState = BK_STANDBY;
                                        }
                                    }
                                    xSemaphoreGive(backendMutex);
                                }
                                delete[] totalReq;
                            } else {
                                // No se pudo leer la PDU completa de la request
                                txEntry.requestOk = false;
                                bytesToHexStr(mbap, 7, txEntry.reqHex, sizeof(txEntry.reqHex));
                            }
                            delete[] pdu;
                        } else {
                            // Longitud MBAP inválida
                            txEntry.requestOk = false;
                            bytesToHexStr(mbap, 7, txEntry.reqHex, sizeof(txEntry.reqHex));
                        }
                    } else {
                        // No se pudo leer el MBAP de la request
                        txEntry.requestOk = false;
                    }

                    // Registrar transacción en el log circular
                    logTransaction(txEntry);
                }
            }
        }

        int activeClients = getActiveClientCount();
        if (activeClients == 0) {
            if (backendClient.connected()) {
                xSemaphoreTake(backendMutex, portMAX_DELAY);
                backendClient.stop();
                xSemaphoreGive(backendMutex);
            }
            if (currentBackendState != BK_STARTUP_PING && currentBackendState != BK_PING_ERR) {
                currentBackendState = BK_WAITING;
            }
        } else {
            if (!backendClient.connected() && currentBackendState != BK_CON_ERR) {
                currentBackendState = BK_STANDBY;
            }
        }

        delay(2);
    }
}

void checkButtons() {
    bool currentOk = digitalRead(BOTON_OK); bool currentBack = digitalRead(BOTON_BACK);
    bool currentMas = digitalRead(BOTON_MAS); bool currentMenos = digitalRead(BOTON_MENOS);

    okPressed = (currentOk == LOW && lastOkState == HIGH); backPressed = (currentBack == LOW && lastBackState == HIGH);
    masPressed = (currentMas == LOW && lastMasState == HIGH); menosPressed = (currentMenos == LOW && lastMenosState == HIGH);

    lastOkState = currentOk; lastBackState = currentBack;
    lastMasState = currentMas; lastMenosState = currentMenos;
    if (okPressed || backPressed || masPressed || menosPressed) delay(40);
}

void handleNavigation() {
    int totalTracked = 0;
    for (int i = 0; i < MAX_TRACKED_IPS; i++) if (trackedClients[i].isUsed) totalTracked++;
    switch (currentMenuState) {
        case MENU_IDLE:
            if (okPressed) { currentMenuState = MENU_MAIN; currentMenuOption = 0; } break;
        case MENU_MAIN:
            if (menosPressed) currentMenuOption = (currentMenuOption + 1) % 7;
            if (masPressed) currentMenuOption = (currentMenuOption - 1 + 7) % 7;
            if (backPressed) currentMenuState = MENU_IDLE;
            if (okPressed) {
                if (currentMenuOption == 0) { currentMenuState = MENU_CLIENTS_LIST; selectedClientIdx = 0; }
                else if (currentMenuOption == 1) { currentMenuState = MENU_TEST_PING; diagnosticResult = "OK:Iniciar Test"; }
                else if (currentMenuOption == 2) { currentMenuState = MENU_TEST_FIXED; diagnosticResult = "OK p/ ID " + String(cfg.testUnitId); }
                else if (currentMenuOption == 3) { currentMenuState = MENU_TEST_SCAN; diagnosticResult = "OK:Iniciar Scan"; }
                else if (currentMenuOption == 4) { isPaused = !isPaused; }
                else if (currentMenuOption == 5) { currentMenuState = MENU_SHUTDOWN; diagnosticResult = "OK:Confirmar"; }
                else if (currentMenuOption == 6) { currentMenuState = MENU_ABOUT; }
            } break;
        case MENU_CLIENTS_LIST:
            if (totalTracked > 0) {
                if (menosPressed) selectedClientIdx = (selectedClientIdx + 1) % totalTracked;
                if (masPressed) selectedClientIdx = (selectedClientIdx - 1 + totalTracked) % totalTracked;
            }
            if (backPressed) currentMenuState = MENU_MAIN;
            if (okPressed && totalTracked > 0) currentMenuState = MENU_CLIENTS_DETAIL; break;
        case MENU_CLIENTS_DETAIL:
        case MENU_ABOUT:
            if (backPressed || okPressed) currentMenuState = MENU_MAIN; break;
        case MENU_TEST_PING:
            if (backPressed) currentMenuState = MENU_MAIN; if (okPressed) ejecutarTestPing(); break;
        case MENU_TEST_FIXED:
            if (backPressed) currentMenuState = MENU_MAIN; if (okPressed) ejecutarTestModbusFijo(); break;
        case MENU_TEST_SCAN:
            if (backPressed) currentMenuState = MENU_MAIN; if (okPressed) ejecutarEscanerModbus(); break;
        case MENU_SHUTDOWN:
            if (backPressed) currentMenuState = MENU_MAIN; if (okPressed) ejecutarApagado(); break;
        default:
            break;
    }
}

void renderUI() {
    display.clearDisplay();
    display.setTextSize(1);

    auto printBottom = [](String left, String right) {
        display.setCursor(0, 56);
        display.print(left);
        display.setCursor(128 - (right.length() * 6), 56);
        display.print(right);
    };

    String ipStr = "Conectando...";
    bool tieneNet = false;

    if (cfg.useEthernet) {
        if (ETH.localIP() != IPAddress(0,0,0,0)) {
            ipStr = ETH.localIP().toString();
            tieneNet = true;
        }
    } else {
        if (WiFi.status() == WL_CONNECTED) {
            ipStr = WiFi.localIP().toString();
            tieneNet = true;
        }
        else if (WiFi.status() == WL_NO_SSID_AVAIL) ipStr = "Sin SSID WiFi";
        else ipStr = "Desconectado";
    }

    int activeSockets = getActiveClientCount();
    int totalTracked = 0;
    for (int i = 0; i < MAX_TRACKED_IPS; i++) if (trackedClients[i].isUsed) totalTracked++;

    switch (currentMenuState) {
        case MENU_IDLE: {
            display.setCursor(0, 0); display.println("PROXY MODBUS");
            display.setCursor(0, 13); display.print("IP: "); display.println(ipStr);

            String serverStatus = "WAITING";
            if (!tieneNet) {
                serverStatus = "OFFLINE";
            } else if (currentBackendState == BK_STARTUP_PING) {
                serverStatus = "PINGING...";
            } else if (currentBackendState == BK_PING_ERR) {
                serverStatus = "PING ERR (" + String(pingCountdown) + "s)";
            } else if (currentBackendState == BK_PAUSED) {
                serverStatus = "PAUSADO";
            } else if (currentBackendState == BK_WAITING) {
                serverStatus = "WAITING";
            } else if (currentBackendState == BK_STANDBY) {
                serverStatus = "STANDBY";
            } else if (currentBackendState == BK_CONNECTED) {
                serverStatus = "CONNECTED";
            } else if (currentBackendState == BK_CON_ERR) {
                serverStatus = "CON-ERR";
            }

            display.setCursor(0, 24); display.print("Server: "); display.println(serverStatus);
            display.setCursor(0, 35); display.print("Disp: ");

            bool ocultarModelOled = (currentBackendState == BK_PAUSED || currentBackendState == BK_PING_ERR || currentBackendState == BK_STARTUP_PING);
            if (ocultarModelOled) {
                display.println("");
            } else {
                display.println(emmaDeviceModel);
            }

            display.setCursor(0, 46); display.print("Clientes: ");
            display.print(activeSockets); display.print("/"); display.println(totalTracked);
            printBottom("", "OK:Menu");
            break;
        }
        case MENU_MAIN: {
            display.setCursor(0, 0); display.println("MENU PRINCIPAL");

            String toggleText = isPaused ? "5. Reanudar Comms" : "5. Pausar Comms";

            const String menuItems[] = {
                "1. Historial IPs",
                "2. Test Ping Red",
                "3. Modbus Fijo",
                "4. Escaner Auto-HA",
                toggleText,
                "6. Apagar Proxy",
                "7. About"
            };

            int startIdx = currentMenuOption - 2;
            if (startIdx < 0) startIdx = 0;
            if (startIdx > 3) startIdx = 3;

            for(int i = 0; i < 4; i++) {
                int itemIdx = startIdx + i;
                display.setCursor(2, 14 + (i * 10));
                display.print(currentMenuOption == itemIdx ? "> " : "  ");
                display.println(menuItems[itemIdx]);
            }

            printBottom("+-:Mover", "OK:Entrar");
            break;
        }
        case MENU_CLIENTS_LIST: {
            display.setCursor(0, 0); display.println("HISTORIAL IPS");
            int mappings[MAX_TRACKED_IPS];
            int currentMapped = 0;
            for (int i = 0; i < MAX_TRACKED_IPS; i++) if (trackedClients[i].isUsed) mappings[currentMapped++] = i;

            if (totalTracked == 0) {
                display.setCursor(0, 28); display.println("Sin IPs registradas");
                printBottom("BACK:Atras", "");
            } else {
                display.setCursor(0, 26); display.print(" -> "); display.println(trackedClients[mappings[selectedClientIdx]].ip.toString());
                String rightTxt = "OK:Ver " + String(selectedClientIdx+1) + "/" + String(totalTracked);
                printBottom("BACK:Atras", rightTxt);
            }
            break; }

        case MENU_CLIENTS_DETAIL: {
            display.setCursor(0, 0); display.println("DETALLES IP");
            int mappings[MAX_TRACKED_IPS];
            int currentMapped = 0;
            for (int i = 0; i < MAX_TRACKED_IPS; i++) if (trackedClients[i].isUsed) mappings[currentMapped++] = i;

            if (totalTracked > 0 && selectedClientIdx < totalTracked) {
                ClientStats sc = trackedClients[mappings[selectedClientIdx]];
                uint32_t currentUptime = millis() / 1000;
                uint32_t elapsedSeconds = currentUptime - sc.lastRequestTimestamp;

                display.setCursor(0, 16); display.print("IP: "); display.println(sc.ip.toString());
                display.setCursor(0, 30); display.print("Peticiones: "); display.println(sc.requestCount);
                display.setCursor(0, 44); display.print("Hace: "); display.print(elapsedSeconds); display.println(" segs");
            }
            printBottom("BACK:Atras", "");
            break; }

        // ====================================================================
        // REVISIÓN SUSTANCIAL: INTERFAZ DE CRÉDITOS 100% CENTRADA POR PÍXEL
        // ====================================================================
        case MENU_ABOUT: {
            // Centrar título "ABOUT" (5 letras * 6px = 30px -> X = (128-30)/2 = 49)
            display.setCursor(49, 0); display.println("ABOUT");

            // Centrar etiqueta "Firmware version:" (17 letras * 6px = 102px -> X = (128-102)/2 = 13)
            display.setCursor(13, 12); display.println("Firmware version:");

            // Centrar variable de versión dinámicamente según su número de dígitos
            int versionX = (128 - (FIRMWARE_VERSION.length() * 6)) / 2;
            display.setCursor(versionX, 22); display.println(FIRMWARE_VERSION);

            // Centrar etiqueta "By" (2 letras * 6px = 12px -> X = (128-12)/2 = 58)
            display.setCursor(58, 36); display.println("By");

            // Centrar firma "Guybrush Threepwood" (19 letras * 6px = 114px -> X = (128-114)/2 = 7)
            display.setCursor(7, 46); display.println("Guybrush Threepwood");

            printBottom("BACK:Atras", "");
            break;
        }

        case MENU_TEST_PING:
            display.setCursor(0, 0); display.println("TEST PING ICMP");
            display.setCursor(0, 26); display.println(diagnosticResult);
            printBottom("BACK:Salir", "OK:Test");
            break;

        case MENU_TEST_FIXED:
            display.setCursor(0, 0); display.println("MODBUS FIJO");
            display.setCursor(0, 20); display.println(diagnosticResult);
            printBottom("BACK:Salir", "OK:Test");
            break;

        case MENU_TEST_SCAN:
            display.setCursor(0, 0); display.println("ESCANER AUTO-HA");
            display.setCursor(0, 26); display.println(diagnosticResult);
            printBottom("BACK:Salir", "OK:Scan");
            break;

        case MENU_SHUTDOWN:
            display.setCursor(0, 0); display.println("APAGAR PROXY");
            display.setCursor(0, 26); display.println(diagnosticResult);
            printBottom("BACK:Salir", "OK:Aceptar");
            break;
        default:
            break;
    }
    display.display();
}

void ejecutarTestPing() {
    diagnosticResult = "Ping en curso..."; renderUI();
    bool exito = Ping.ping(targetModbusIP, 3);
    if (exito) { diagnosticResult = "PING OK! Red Viva.\nTiempo: " + String(Ping.averageTime()) + " ms"; }
    else { diagnosticResult = "PING FALLIDO!\nHost Inalcanzable"; }
}

void ejecutarTestModbusFijo() {
    diagnosticResult = "Lanzando ID " + String(cfg.testUnitId) + "..."; renderUI();
    if (xSemaphoreTake(backendMutex, pdMS_TO_TICKS(3000)) == pdTRUE) {
        if (backendClient.connected()) backendClient.stop();
        if (backendClient.connect(targetModbusIP, cfg.modbusPort)) {
            uint8_t reqFrame[12];
            buildTestRequest(cfg.testUnitId, reqFrame);
            backendClient.write(reqFrame, 12);
            uint8_t resMbap[7];
            if (readExact(backendClient, resMbap, 7, 500)) {
                uint16_t rLen = (resMbap[4] << 8) | resMbap[5];
                if (rLen >= 3 && rLen < 260) {
                    uint16_t pduLen = rLen - 1;
                    uint8_t* resPdu = new uint8_t[pduLen];
                    if (readExact(backendClient, resPdu, pduLen, 1500)) {
                        if (isTestReply(resPdu[0])) {
                            emmaDeviceModel = testReplyLabel(resPdu, pduLen);
                            diagnosticResult = "OK! Leido:\n" + emmaDeviceModel;
                            checkEmmaStartup = false;
                        } else if (isTestException(resPdu[0])) {
                            diagnosticResult = "Modbus Ok!\nRespuesta Excepcion Viva";
                            emmaDeviceModel = "SmartHEMS";
                            checkEmmaStartup = false;
                        } else {
                            diagnosticResult = "Err Modbus: 0x" + String(resPdu[0], HEX);
                        }
                    } else { diagnosticResult = "Error Lectura PDU"; }
                    delete[] resPdu;
                } else { diagnosticResult = "MBAP Invalido"; }
            } else { diagnosticResult = "Timeout sin respuesta"; }
            backendClient.stop();
        } else { diagnosticResult = "Fallo TCP IP:502"; }
        currentBackendState = BK_STANDBY;
        xSemaphoreGive(backendMutex);
    } else { diagnosticResult = "Canal Bus Bloqueado"; }
}

void ejecutarEscanerModbus() {
    uint8_t idsAProbar[] = {0, 1, 2, 3, 6, 16, 100, 255};
    bool idEncontrado = false;
    uint8_t idExitoso = 0;
    String textoDetectado = "";

    diagnosticResult = "Buscando Inversor...";
    renderUI();

    if (xSemaphoreTake(backendMutex, pdMS_TO_TICKS(15000)) == pdTRUE) {
        for (size_t i = 0; i < sizeof(idsAProbar); i++) {
            uint8_t idActual = idsAProbar[i];
            diagnosticResult = "Probando ID: " + String(idActual) + "...";
            renderUI();

            if (backendClient.connected()) backendClient.stop();

            if (backendClient.connect(targetModbusIP, cfg.modbusPort)) {
                uint8_t reqFrame[12];
                buildTestRequest(idActual, reqFrame);
                backendClient.write(reqFrame, 12);

                uint8_t resMbap[7];
                if (readExact(backendClient, resMbap, 7, 500)) {
                    uint16_t rLen = (resMbap[4] << 8) | resMbap[5];
                    if (rLen >= 3 && rLen < 260) {
                        uint16_t pduLen = rLen - 1;
                        uint8_t* resPdu = new uint8_t[pduLen];

                        if (readExact(backendClient, resPdu, pduLen, 500)) {
                            if (isTestReply(resPdu[0])) {
                                textoDetectado = testReplyLabel(resPdu, pduLen);
                                idExitoso = idActual;
                                idEncontrado = true;
                            }
                        }
                        delete[] resPdu;
                    }
                }
                backendClient.stop();
            }
            if (idEncontrado) break;
            delay(200);
        }
        currentBackendState = BK_STANDBY;
        xSemaphoreGive(backendMutex);

        if (idEncontrado) {
            diagnosticResult = "ID: " + String(idExitoso) + "\nLeido: " + textoDetectado;
            emmaDeviceModel = textoDetectado;
            checkEmmaStartup = false;
        } else {
            diagnosticResult = "Escaneo Fallido.\nNingun ID responde.";
        }
    } else {
        diagnosticResult = "Canal Bus Bloqueado";
    }
}

void ejecutarApagado() {
    diagnosticResult = "Cerrando TCP...";
    currentBackendState = BK_SHUTDOWN;
    renderUI();

    if (xSemaphoreTake(backendMutex, pdMS_TO_TICKS(2000)) == pdTRUE) {
        if (backendClient.connected()) {
            backendClient.stop();
        }
        xSemaphoreGive(backendMutex);
    }

    proxyServer.end();

    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i] && clients[i].connected()) {
            clients[i].stop();
        }
    }

    delay(500);

    display.clearDisplay();

    display.setTextSize(2);
    display.setTextColor(SH110X_WHITE);
    display.setCursor(18, 0);
    display.println("APAGADO");

    display.setTextSize(1);
    display.setCursor(12, 18);
    display.println("Safe to disconnect");

    display.drawLine(10, 28, 118, 28, SH110X_WHITE);

    display.setCursor(10, 33);
    display.println("ModbusTCP: DISABLED");
    display.setCursor(10, 43);
    display.println("Dashboard: ENABLED");
    display.setCursor(10, 53);
    display.println("OTA:       ENABLED");

    display.display();

    while(true) {
        ArduinoOTA.handle();
        webServer.handleClient();
        delay(10);
    }
}
