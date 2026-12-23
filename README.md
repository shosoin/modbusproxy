# 🔋 ESP32 Modbus TCP Proxy & Multiplexer for Huawei EMMA & SUN2000 (v6.4-0)

Este repositorio contiene el firmware de grado industrial desarrollado para **ESP32** (optimizado para conexión por cable físico mediante la pila Ethernet nativa del chip LAN8720 en placas WT32-ETH01, o mediante su antena WiFi interna). El dispositivo actúa como un **escudo de red, proxy transparente bajo demanda (On-Demand) y multiplexor de canales Modbus TCP**.

Su propósito fundamental es solucionar de forma definitiva el problema crítico de bloqueo y baneo por DDoS en los ecosistemas residenciales e industriales de **Huawei (SmartGuard / EMMA / Inversores SUN2000)**. Estos equipos cuentan con un firmware estricto que solo tolera **un único cliente TCP concurrente en el puerto 502**, tirando la conexión o aplicando listas negras si Home Assistant, cargadores de vehículos eléctricos (ej: V2C) o sistemas de analítica locales intentan leer métricas de forma simultánea.

> 🌐 **English documentation available:** [README.en.md](README.en.md)

---

## 💡 Hardware mínimo — funciona sin pantalla ni botones

**Solo necesitas un ESP32 con WiFi** para poner en marcha el proxy. La pantalla OLED y los botones físicos son opcionales: añaden comodidad y diagnóstico local, pero el firmware es completamente funcional sin ellos.

| Componente | ¿Necesario? | Notas |
|---|:---:|---|
| ESP32 (cualquier variante con WiFi) | ✅ Sí | `esp32dev`, NodeMCU-32S, Wemos D1 Mini32, etc. |
| Conexión WiFi o Ethernet a tu red local | ✅ Sí | WiFi integrado en cualquier ESP32 |
| Pantalla OLED SH1106 (I2C) | ❌ Opcional | Menú de diagnóstico local |
| Botones físicos (OK, +, −, BACK) | ❌ Opcional | Solo necesarios si usas la pantalla |
| Placa WT32-ETH01 (Ethernet nativo) | ❌ Opcional | Recomendada para instalación permanente |

Sin pantalla ni botones, toda la gestión se realiza desde el navegador web (`http://<IP_ESP32>/`) y la API REST (`/api/status`). El Modo Setup (configuración inicial) también funciona en modo headless: el ESP32 levanta un punto de acceso WiFi al que te conectas desde el móvil o el ordenador.

> **Para empezar rápido:** flashea el firmware en cualquier ESP32 con WiFi, configura `secrets.h` con tu SSID y la IP de tu EMMA, y conéctate a la web del proxy. No hace falta soldar nada.

---

## 🗺️ Arquitectura de Red e Intermediación

El ESP32 se sitúa estratégicamente en la red local como un escudo y distribuidor de tráfico transparente ("On-Demand Proxy").

```text
+--------------------+ 
|   Home Assistant   | ----+
| (Integración Solar)|     |     +-------------------+      +-------------------------+
+--------------------+     |     |   ESP32 FIRMWARE  |      |   HUAWEI EMMA BACKEND   |
                           +---> |   Proxy Multiplex | ---> |      (IP: <IP_EMMA>)    |
+--------------------+     |     |    (Puerto 502)   |      |                         |
| Navegador / API    | ----+     +-------------------+      |  [ID 00]: SmartHEMS     |
| (Web y JSON Status)|     |               |                |  [ID 06]: SUN2000 (10kW)|
+--------------------+     |       [Pantalla OLED]          +-------------------------+
                           |       Métricas y Tests
+--------------------+     |
| Pantalla OLED Local| ----+   (opcional)
|  (Menú Diagnóstico)|
+--------------------+

```

---

## 🔧 Configuración local (antes de compilar)

Este proyecto usa **tres archivos locales gitignoreados** para mantener tus credenciales e IPs fuera del repositorio. Cada uno tiene un `.template` de ejemplo que debes copiar y rellenar con tus valores reales.

### 1. `src/secrets.h` — Credenciales del firmware

Necesario para compilar. Define los valores por defecto que se cargan en el primer arranque del ESP32 (antes de configurar desde la web).

```bash
cp src/secrets.h.template src/secrets.h
```

Edita `src/secrets.h`:

```cpp
#define DEFAULT_WIFI_SSID      "TU_SSID_WIFI"
#define DEFAULT_WIFI_PASSWORD  "TU_PASSWORD_WIFI"
#define DEFAULT_MODBUS_IP      "192.168.x.x"   // IP de tu EMMA o inversor
#define DEFAULT_MODBUS_PORT    502
#define DEFAULT_LOCAL_IP       "192.168.x.x"   // IP que tendrá el proxy en tu red
#define DEFAULT_GATEWAY        "192.168.x.1"   // Puerta de enlace de tu router
#define DEFAULT_SUBNET         "255.255.255.0"
#define DEFAULT_DNS            "192.168.x.1"
#define DEFAULT_OTA_PASSWORD   "tu_password_ota"
```

> Una vez que el dispositivo arranca y guarda la configuración desde la web, estos defaults dejan de tener efecto. Solo son necesarios para el primer flash.

---

### Flujo de despliegue recomendado

Antes de actualizar producción, verificar siempre el nuevo firmware en el entorno de test:

```bash
# 1. Apuntar secrets.h al entorno de test (emulador + IP .213) y subir
pio run -e TEST_ota -t upload

# 2. Verificar que el proxy de test arranca y conecta con el emulador
curl http://192.168.254.213/api/status

# 3. Solo si todo va bien: apuntar secrets.h a producción (EMMA real + IP .211) y subir
pio run -e PROD_ota -t upload
```

> **Regla:** nunca actualizar producción sin haber probado antes la misma versión en test.

---

### 2. `secrets.ini` — Contraseña OTA e IPs de upload (PlatformIO)

Necesario para subir firmware por OTA con los perfiles `PROD_ota` y `TEST_ota`.

```bash
cp secrets.ini.template secrets.ini
```

Edita `secrets.ini`:

```ini
[secrets]
ota_password = tu_password_ota   ; debe coincidir con DEFAULT_OTA_PASSWORD
prod_ip      = 192.168.x.x       ; IP del ESP32 en producción
test_ip      = 192.168.x.x       ; IP del ESP32 de pruebas
```

---

### 3. `scripts/local_config.py` — IPs para los scripts de diagnóstico

Opcional pero recomendado. Sin este archivo los scripts requieren el argumento `--host` en cada ejecución.

```bash
cp scripts/local_config.py.template scripts/local_config.py
```

Edita `scripts/local_config.py`:

```python
DEFAULT_HOST = "192.168.x.x"   # IP por defecto para escaner_huawei y test_emma

SERVIDORES = {
    "emulador":   "192.168.x.x",
    "proxy_test": "192.168.x.x",
    "produccion": "192.168.x.x",
    "emmareal":   "192.168.x.x",
}
```

---

### Resumen de archivos locales

| Archivo | Copia desde | Afecta a |
|---|---|---|
| `src/secrets.h` | `src/secrets.h.template` | Compilación del firmware |
| `secrets.ini` | `secrets.ini.template` | Upload OTA con PlatformIO |
| `scripts/local_config.py` | `scripts/local_config.py.template` | Scripts de diagnóstico Python |

---

## 🚀 Historial de Versiones y Novedades

### 🟢 Versión 6.4-0 (Actual)

* **Fuera el `v2c-huawei-dongle-emulator`:** los cargadores V2C Trydan tienen un modo de medidor **Huawei EMMA** nativo (tipo de dispositivo *Medidor* → *Huawei EMMA*, IP del proxy) que lee directamente del EMMA, sin traducciones. Se eliminan el emulador, sus opciones de `/config` y `emu_on` de `/api/status`; sus claves NVS se borran al guardar la configuración.
* **Rollback y reinicios voluntarios:** guardar la configuración, *Reiniciar* o *Factory Reset* desde la web en los primeros 30 s de un firmware nuevo lo devolvía a la versión anterior (el reinicio llegaba antes de validarlo). Ahora un reinicio pedido desde la web valida antes el firmware: si sirve la web, funciona.
* **Se mantienen** la vigilancia de cliente (modo debug, `/watch.csv`) y el arreglo de las plazas de cliente de la 6.3-0.
* **V2C con EMMA, referencia:** lee del EMMA (Unit ID 0) `30354` (FV), `30358` (red, + = exportación), `30360` (batería), `31665` ×6 (potencia por fase del medidor del EMMA) y `31921` ×6 (potencia por fase de un medidor externo), y `47077` (potencia máxima de descarga de batería) del Unit ID indicado en la **dirección COM**, que debe ser el del inversor (p. ej. `6`). Con COM 0 esa lectura da excepción `0x03`.

### 🔵 Versión 6.3-0

* **Vigilancia de cliente (modo debug):** En `/config` → *Diagnóstico y emulación* se activa y se indica una IP (p. ej. un cargador V2C). El proxy registra todas sus peticiones: un **catálogo** con cada combinación distinta de Unit ID / función / registro / cantidad (peticiones, OK, excepciones, sin respuesta, emuladas, primera y última vez, últimos datos) y las **últimas 400 peticiones**. Se ve en *Log Modbus* y se descarga en `GET /watch.csv`; `POST /watch/clear` lo borra. Solo en RAM: se pierde al reiniciar.
* **`v2c-huawei-dongle-emulator`:** Los cargadores V2C en modo *Huawei dongle* leen la potencia de red del contador en el registro `37113` (FC03, 2 regs, I32 W, + = exportación). Si el contador está en un **EMMA**, el inversor responde excepción `0x03`. Con el emulador activo esa lectura la contesta el proxy con el dato del EMMA (por defecto Unit ID `0`, registro `31657`, signo invertido; los tres configurables), con el Transaction ID y Unit ID del cliente. El resto del tráfico pasa igual. En el log esas respuestas salen marcadas `EMU`.
* **Plazas de cliente que no se liberaban:** un cliente que desaparece sin cerrar el TCP (p. ej. al reiniciarse) dejaba su plaza ocupada para siempre. Ahora se cierran las plazas sin peticiones en 5 min y, con las 4 ocupadas, un cliente nuevo desplaza al que lleva más de 30 s sin hablar.
* **`/api/status`** añade `free_heap`, `watch_on`, `watch_ip`, `watch_total` y `emu_on`.

### 🔵 Versión 6.2-0

* **Actualización de firmware desde la web (issue #16):** Nueva pestaña **Firmware** con la versión instalada, la partición en uso, el estado de validación y el espacio disponible. Permite subir el `modbusproxy-<versión>-firmware.bin` de las [releases](https://github.com/shosoin/modbusproxy/releases) sin PlatformIO ni cable USB.
* **Verificación antes y durante la subida:** El navegador comprueba que el fichero es una imagen de aplicación ESP32 (y avisa si se elige por error la `factory.bin`), que lleva la marca del proyecto `MBPXY-FW:<versión>;` y compara versiones (más nueva / igual / downgrade). Es obligatorio aceptar un aviso de responsabilidad. El ESP32 vuelve a buscar la marca mientras recibe el fichero y descarta cualquier firmware ajeno sin tocar el arranque; `Update` valida la integridad (SHA-256).
* **Rollback automático:** Un firmware recién instalado (por web u OTA) arranca *pendiente de validar* y solo se confirma tras 30 s funcionando con red. Si se reinicia antes, el bootloader vuelve solo a la versión anterior.
* **Releases automáticas:** El CI publica en cada versión nueva de `main` una Release con `firmware.bin` (actualizaciones), `factory.bin` (equipos nuevos), bootloader, particiones y checksums.
* **Versión única:** La versión se define en `#define FW_VERSION` (la leen el firmware, el CI y `pre_upload.py`). `/api/status` añade `firmware_version`.

### 🔵 Versión 6.1-0

* **Test Target configurable (issue #12):** El test Modbus de arranque deja de estar fijado a la EMMA. En `/config` y en el portal de Setup, dentro de "Destino Modbus TCP", se elige el tipo de dispositivo (`EMMA`, `SUN2000` o `Personalizado`), se activa o desactiva el test y se definen los 4 datos de la petición: Unit ID, función, registro inicial y número de registros. En Personalizado todos son libres y la web avisa de que van bajo responsabilidad del usuario.
* **Persistencia y migración:** Los valores se guardan en NVS. Al actualizar desde 6.0-0 se inicializan con los de la EMMA (`0 / FC03 / 30000 / 15`, test activado), por lo que el comportamiento no cambia hasta que se modifiquen.
* **Validación por función:** El test acepta la respuesta normal de la función pedida o su excepción (`FC | 0x80`), y la lectura del texto de respuesta comprueba los límites del buffer.
* **`/api/status`** añade `target_profile`, `startup_check`, `test_unit_id`, `test_function`, `test_register` y `test_reg_count`.

### 🔵 Versión 6.0-0

* **Interfaz web multilingüe (i18n):** La interfaz web del proxy ahora soporta múltiples idiomas de forma dinámica. El usuario puede seleccionar el idioma en la página de Configuración sin necesidad de recompilar el firmware. El idioma elegido se guarda en la NVS del ESP32 y persiste entre reinicios.
* **Idiomas incluidos:** Español (por defecto), English e Deutsch. Los tres idiomas cubren el 100 % de los textos de la interfaz: portal de setup, dashboard, log Modbus, página de configuración, página de apagado y página de reinicio.
* **Arquitectura de traducción basada en structs C++:** Todas las cadenas de texto se almacenan en flash (`.rodata`) dentro de structs `const LangStrings` — cero overhead de RAM. El selector activo es un puntero global `L` que se establece en el arranque mediante `i18nInit(cfg.lang)`.
* **Extensible por la comunidad:** Añadir un idioma nuevo consiste en crear un único archivo `.hpp` bajo `src/i18n/` siguiendo la plantilla de `strings.hpp`, incluirlo en `i18n.hpp` y añadir el caso correspondiente en `i18nInit()`. No requiere tocar los handlers web.

### 🟡 Versión 4.0.0

* **Actualizaciones Inalámbricas Permanentes (OTA):** Inclusión de la pila `ArduinoOTA` en el puerto de red `3232`. Permite flashear nuevas versiones del código a través del cable Ethernet o WiFi de forma remota. Cuenta con una pantalla de carga dedicada en el OLED local que muestra la barra de progreso en tiempo real (`UPDATING (OTA)`) y verificación final de éxito (`SUCCESS!!`).
* **Seguridad Blindada (Anti-Git):** Sistema de doble autenticación inalámbrica protegido contra filtraciones en repositorios públicos. La contraseña viaja cifrada mediante inyección local en PlatformIO combinando un archivo `secrets.ini` (oculto en `.gitignore`) con las directivas de preprocesador de `secrets.h`.
* **Menú About Centrado por Píxel:** Nueva pantalla de créditos integrada en la interfaz física. Calcula dinámicamente la longitud de la cadena de caracteres en memoria para centrar de forma exacta la versión del firmware. Rinde homenaje al mítico pirata Guybrush Threepwood.
* **Apagado Pasivo con Servicios Vivos:** Rediseño total de la subrutina de desmantelamiento seguro. Al pulsar "Apagar Proxy", el núcleo detiene estrictamente toda la comunicación Modbus TCP (liberando el slot de Huawei de inmediato), pero **mantiene vivos los hilos de execution del Servidor Web, la API JSON y el oyente OTA**. El equipo entra en un modo de bajo consumo Modbus sin quedar incomunicado de la red.

### 🟡 Versión 3.2

* **API REST JSON:** Implementación de un endpoint dedicado (`http://<IP_ESP32>/api/status`) que devuelve la telemetría del proxy, contadores de clientes y diagnóstico en formato JSON puro para integraciones externas.
* **Integridad Atómica Estricta:** El protocolo de primado inicial fue refinado para pedir bloques exactos de 15 registros al consultar el modelo de la EMMA, evitando excepciones de datos y respetando las reglas de memoria de Huawei.

### 🔵 Versión 2.0

* **Monitorización Web HTTP:** Inclusión de un dashboard accesible vía navegador en el puerto 80 con estadísticas de estado en tiempo real, registro de IPs clientes y depuración Modbus.
* **Reensamblador Anti-Fragmentación TCP:** Un motor robusto que detecta paquetes TCP divididos o mutilados por Home Assistant, los junta en el búfer local y los envía a la EMMA de forma limpia y continua.
* **Escudo de Cuarentena Inteligente:** Antes de abrir la pasarela a los clientes, el ESP32 realiza un **Ping ICMP** seguido de un test de lectura Modbus. Si la EMMA está reiniciándose o no hay red, el proxy bloquea a los clientes (Cuarentena) protegiendo a Huawei de recibir un ataque de denegación de servicio (DDoS) involuntario.

---

## ⚙️ Opciones de Configuración del Código (src/proxy_operativo.hpp)

El comportamiento completo de la placa y la pila de red se administra mediante variables estáticas parametrizables situadas en la parte superior del archivo principal:

* `USE_ETHERNET` (`const bool`): `false` para usar la antena interna WiFi del ESP32. `true` para enrutar todo el tráfico por el cable físico usando la pila Ethernet nativa (ej: LAN8720).
* `USE_DHCP` (`const bool`): `true` para solicitar una IP dinámica al router de la vivienda. `false` para forzar la IP estática de rescate configurada en el firmware.
* `ROTATE_SCREEN` (`const bool`): `true` aplica un giro físico de 180 grados a la visualización del OLED SH1106. `false` mantiene la orientación estándar.
* **Dispositivo destino / test de arranque** (antes `MODBUS_FIXED_ID` y `MODBUS_TEST_REG`, ahora configurables en la subsección **Test Target** de "Destino Modbus TCP", tanto en `/config` como en el portal de Setup — issue #12):
  * **Tipo de dispositivo:** `EMMA`, `SUN2000` o `Personalizado`. Cada perfil es un preset de los 4 datos de la petición (tabla `TARGET_PROFILES`).
  * **Test de conexión al arrancar:** activado por defecto. Si se desactiva, se salta el Peaje 2 y la pasarela se abre en cuanto responde el ping (el ping, a la IP destino, se mantiene siempre).
  * **Los 4 datos de la petición:** Unit ID, código de función, registro inicial y número de registros. EMMA = `0 / FC03 / 30000 / 15`, SUN2000 = `1 / FC03 / 30000 / 15`. En EMMA y SUN2000 solo el Unit ID es editable; en Personalizado, los 4 son libres (función 1–127, registro y cantidad 0–65535) y la web muestra un aviso de que los valores van bajo responsabilidad del usuario. El test pasa con la respuesta normal de esa función o con su excepción (FC | 0x80). Ojo: una función de escritura modificaría el equipo en cada intento.
  * El Unit ID solo afecta al test y a los diagnósticos del menú; las peticiones de los clientes se reenvían con su propio Unit ID.
  * **Persistencia:** se guardan en NVS y sobreviven a reinicios y flasheos (USB u OTA). Al actualizar desde un firmware anterior, si no existen, se inicializan con los valores de la EMMA.
  * `/api/status` expone `target_profile`, `startup_check`, `test_unit_id`, `test_function`, `test_register` y `test_reg_count`.
* `RECONNECT_DELAY` (`const uint32_t`): Tiempo de espera en milisegundos (`5000` ms) que aplica el proxy antes de reintentar una conexión contra el puerto 502 de Huawei si el socket se rompe, evitando baneos por reintentos infinitos en ráfaga (Anti-DDoS).
* `FW_VERSION` (`#define`) / `FIRMWARE_VERSION` (`const String`): Versión semántica del programa activo; se cambia solo en `FW_VERSION`. La usan también el CI (nombre de la Release), `pre_upload.py` y la marca `FW_MARKER` que verifica la pestaña Firmware. Se que se renderizará de forma centrada en el menú local. También se usa como sufijo del nombre del AP WiFi en Modo Setup (`modbusproxy-<version>`).

---

## 🛡️ Lógica de Arranque y Chequeos de Red (Doble Peaje)

Para garantizar que Home Assistant o cualquier cliente secundario jamás provoquen un baneo en el cortafuegos de Huawei, el proxy implementa un **"Doble Peaje de Seguridad"** asíncrono gestionado por la máquina de estados del backend en el Core 0. Hasta que la placa no supera con éxito ambos peajes, el puerto público `502` del proxy permanece cerrado para el exterior:

### Peaje 1: El Test de Ping ICMP (Capa 3)

* Nada más obtener red local, el proxy entra en el estado `BK_STARTUP_PING`. Lanza ráfagas de pings ICMP directos a la IP configurada de Huawei (`MODBUS_SERVER_IP`).
* Si el host no responde (porque la EMMA se está reiniciándose o el enlace físico está caído), el sistema transiciona a `BK_PING_ERR`, bloquea el servidor local y muestra una cuenta atrás de **30 segundos** antes de volver a comprobarlo. Esto evita saturar de sockets TCP a un equipo que está apagado o incomunicado.

### Peaje 2: El Primado Atómico Modbus (Capa 4 / Capa 7)

* **La inyección quirúrgica:** Abre un único socket TCP hacia el puerto Modbus configurado e inyecta la petición configurada en Test Target (por defecto FC03, 15 registros desde el 30000 al Unit ID 0, EMMA).
* **El porqué de los 15 registros (Integridad Atómica):** Huawei exige integridad atómica en la lectura de sus cadenas de texto (Strings). El nombre del modelo en el registro 30000 ocupa exactamente 15 registros (30 bytes). Si un cliente le pide una longitud menor (como 10 registros), el firmware de Huawei considera que se está fragmentando una variable indivisible y responde con un código de error de datos `0x03`. Al pedir la longitud exacta de 15, la comunicación se realiza de forma limpia.
* **Criterio de Vida Inteligente (Detector de Excepciones):** El proxy analiza el código de función devuelto. Si recibe un éxito (`0x03` o `0x04`), extrae los bytes del texto (ej: `SmartHEMS`) y libera la pasarela. Pero si el equipo responde con un código de excepción de error legítimo de Huawei (`0x83` o `0x84`), el proxy **da por superado el peaje igualmente**. Esto es debido a que un dispositivo que responde con una excepción Modbus oficial es un equipo activo, libre y cuyo cortafuegos está escuchando perfectamente.

Una vez superados ambos peajes, el estado cambia a `BK_WAITING` y se abren las compuertas para Home Assistant.

---

## 💻 Panel de Control Web (Dashboard HTTP)

El dispositivo levanta un servidor web en el puerto estándar `80` que se refresca automáticamente cada 5 segundos para ofrecer un entorno de monitorización desde cualquier navegador ingresando en `http://<IP_ESP32>/`. El dashboard incluye:

* **Estado del Servidor:** Muestra con códigos de colores semafóricos el estado real del túnel hacia la EMMA (`STANDBY` en naranja, `CONNECTED` en verde, `CON-ERR`/`PING ERROR` en rojo y `APAGADO` en rojo destacado en caso de desconexión segura pasiva).
* **Información de Hardware:** Refleja el string del dispositivo identificado (ej: `SmartHEMS`) y el recuento de conexiones TCP activas de clientes sobre el total permitido (`X / 4`).
* **Caja Naranja de Depuración del Primado Inicial:** Un bloque visual crítico que se muestra si la comprobación inicial está activa, detallando el número total de intentos de conexión, la fase de control de texto exacta, la última trama Hexadecimal enviada, la última trama Hexadecimal recibida del bus y el diagnóstico descriptivo del último error en caso de fallo.
* **Historial Dinámico de IPs Clientes:** Una tabla estructurada que registra las últimas 10 direcciones IP únicas que han atacado el proxy Modbus, sumando el total acumulado de peticiones por cliente y calculando de forma elástica cuántos segundos hace que enviaron su última trama.
* **Apagado Seguro:** Un botón rojo destacado que llama al endpoint `/apagar`, liberando inmediatamente el slot de la EMMA antes de desconectar físicamente el ESP32, manteniendo el servidor web y la OTA disponibles de fondo.

---

## ⬆️ Actualización de Firmware desde la Web (pestaña Firmware)

Para equipos que ya tienen el firmware funcionando. Un ESP32 nuevo se flashea una única vez por USB con `modbusproxy-<versión>-factory.bin`:

```bash
esptool.py --chip esp32 write_flash 0x0 modbusproxy-<versión>-factory.bin
```

**Pasos:**

1. Descarga `modbusproxy-<versión>-firmware.bin` de [GitHub Releases](https://github.com/shosoin/modbusproxy/releases).
2. Abre `http://<IP_ESP32>/firmware`. Verás la versión instalada, la partición en uso (`app0`/`app1`), el estado y el espacio disponible.
3. Elige el fichero. Antes de subir nada, el navegador comprueba:
   * que es una imagen de aplicación ESP32 (cabecera `0xE9`, chip ESP32). Si eliges `factory.bin`, avisa de que uses `firmware.bin`;
   * que lleva la marca del proyecto `MBPXY-FW:<versión>;` (no deja instalar firmwares de otros proyectos);
   * la versión: *actual → fichero*, indicando si es más nueva, la misma o un downgrade;
   * que el fichero cabe en la partición.
4. Acepta el aviso de responsabilidad y pulsa **Actualizar**. El proxy deja de atender clientes, el OLED muestra el progreso (`UPDATE WEB`) y al terminar el equipo se reinicia. La página espera a que vuelva y muestra la versión nueva.

**Seguridad del proceso:**

* El ESP32 escribe en la partición OTA **libre**: la versión en uso no se toca hasta que la nueva está completa y verificada.
* El ESP32 vuelve a buscar la marca del proyecto en el flujo recibido. Si no está, descarta la subida sin cambiar el arranque, aunque alguien se salte la verificación del navegador. `Update` valida además la integridad de la imagen (SHA-256).
* **Rollback:** el firmware nuevo arranca *pendiente de validar* y se confirma tras 30 s funcionando con red (o al llegar al portal de Setup). Si se reinicia antes (crash, reset), el bootloader vuelve solo a la versión anterior. Vale también para las actualizaciones por ArduinoOTA. Un firmware que se cuelgue **sin** reiniciarse no se revierte: habría que recuperarlo por USB.
* La configuración (NVS) se conserva.
* **Límites:** por web u OTA no se pueden cambiar la tabla de particiones ni el bootloader; eso requiere USB. La pestaña no tiene contraseña, igual que `/config`: el proxy está pensado para redes locales de confianza.

---

## 🔎 Diagnóstico: vigilancia de cliente

En `/config` → *Diagnóstico* se activa la **vigilancia de cliente** y se indica una IP. El proxy registra todas sus peticiones:

* **Catálogo:** una fila por cada combinación de Unit ID / función / registro / cantidad, con peticiones, OK, excepciones, sin respuesta, primera y última vez y últimos datos OK. Sirve para saber qué lee un equipo (ingeniería inversa) y detectar si cambia.
* **Últimas 400 peticiones** de esa IP.

Se ve en *Log Modbus* y se descarga en `GET /watch.csv`; `POST /watch/clear` lo borra. Solo en RAM: se pierde al reiniciar.

---

## 📊 Monitorización remota vía API REST JSON

Para permitir integraciones nativas con sistemas externos o crear sensores de diagnóstico dedicados en Home Assistant, el firmware expone un endpoint JSON optimizado de solo lectura en la ruta:
👉 `GET http://<IP_ESP32>/api/status`

La respuesta se genera concatenando buffers en memoria para eliminar el uso de librerías pesadas de terceros, garantizando una respuesta en microsegundos bajo la estructura estándar:

```json
{
  "firmware_version": "6.4-0",
  "uptime_seconds": 3245,
  "backend_state": "CONNECTED",
  "device_model": "SmartHEMS",
  "active_clients": 1,
  "max_clients": 4,
  "debug_attempts": 1,
  "debug_stage": "Completado. Pasarela liberada para Home Assistant.",
  "debug_error": "Ninguno (¡Éxito absoluto!)"
}

```

---

## 🎛 Manual del Menú de Hardware e Interfaz OLED (Local)

En su estado en reposo (`MENU_IDLE`), el OLED SH1106 muestra la IP local del proxy, el estado de conexión del backend, el nombre del modelo detectado y el contador de sockets (`X/4`). Al pulsar el botón **OK**, el dispositivo suspende el renderizado de reposo y entra en el menú de diagnóstico avanzado navegable con los botones **[+]**, **[-]** y **[BACK]**:

### 1. Historial IPs

* **Funcionalidad:** Muestra una lista secuencial de todas las direcciones IP de los clientes registrados que han enviado tramas al dispositivo.
* **Operación:** Al seleccionar una IP con el botón **OK**, desglosa la dirección IP, el número total de consultas acumuladas y el tiempo transcurrido en segundos desde que envió su última petición Modbus.

### 2. Test Ping Red

* **Funcionalidad:** Fuerza una auditoría instantánea en Capa 3 contra la EMMA ignorando la máquina de estados general.
* **Operación:** Lanza 3 paquetes de pings ICMP asíncronos. Si el host responde, imprime en pantalla `PING OK!` junto con el tiempo medio de respuesta en milisegundos (`Tiempo: X ms`). Si falla, imprime `PING FALLIDO! Host Inalcanzable`.

### 3. Modbus Fijo

* **Funcionalidad:** Realiza un test de inyección manual de comandos en Capa 7 hacia el dispositivo destino utilizando los parámetros por defecto de los peajes.
* **Operación:** Abre un socket manual, inyecta la trama de 15 registros al ID 0, registro 30000, e inspecciona la respuesta en pantalla. Muestra el texto ASCII limpio devuelto por la EMMA o intercepta el código de excepción en formato legible.

### 4. Escaner Auto-HA

* **Funcionalidad:** Modos de búsqueda forense automáticos para mapear el bus RS485/Modbus de forma desasistida.
* **Operación:** Emula el descubrimiento de integraciones de domótica. Recorre secuencialmente los IDs sospechosos (`0, 1, 2, 3, 6, 16, 100, 255`), incluyendo de manera estricta el **ID 00 (EMMA)** y el **ID 06 (Inversor SUN2000)**. Lanza una petición de lectura de 15 registros al bloque 30000. Para cada ID, abre y cierra el socket de manera estricta con un retraso deliberado para **burlar el cortafuegos de Huawei**. Si localiza un ID válido, detiene el bucle y muestra el resultado en el OLED (ej: *"ID: 6 Leido: SUN2000-10K-LC0"*).

### 5. Pausar / Reanudar Comms

* **Funcionalidad:** Interruptor de aislamiento rápido por software (Modo Mantenimiento).
* **Operación:** Al pulsar **OK** sobre esta opción, el flag global `isPaused` se invierte de estado. Cuando está pausado, el proxy cierra de inmediato el cliente del backend, tira todas las conexiones TCP de los clientes entrantes en el puerto 502 y congela el servicio Modbus, permitiendo al usuario realizar labores de mantenimiento sin que Home Assistant intente reconectar.

### 6. Apagar Proxy

* **Funcionalidad:** Procedimiento de desmantelamiento y aislamiento seguro de la electrónica.
* **Operación:** Al confirmar la selección con **OK**, el ESP32 ejecuta la rutina `ejecutarApagado()`. Desconecta ordenadamente el socket de Huawei y detiene la instancia del `proxyServer` Modbus para liberar los descriptores en red de los clientes activos. Borra la pantalla e imprime un desglose técnico estático:
* **ModbusTCP: DISABLED** (La EMMA queda 100% libre y protegida de tráfico).
* **Dashboard: ENABLED** (La interfaz web sigue sirviendo telemetría histórica).
* **OTA: ENABLED** (Permite sacarlo de este estado de letargo enviando un nuevo firmware por red).



### 7. About

* **Funcionalidad:** Pantalla informativa de autoría y versión.
* **Operación:** Renderiza de forma totalmente simétrica y centrada por píxel la versión semántica activa del programa bajo los créditos del desarrollador Guybrush Threepwood. Al pulsar **BACK** o **OK** regresa inmediatamente al menú principal.

---

## 🛠️ Mapeo de Hardware y Distribución de Pines (WT32-ETH01)

Para orientarse físicamente en la placa base: mirar el módulo WT32-ETH01 por su **cara trasera** (la que no lleva componentes y tiene serigrafiado `ESP32-ETH01 v1.4`), con el conector de red **RJ45 abajo**. Los pines se numeran como en el dibujo de más abajo: la **columna izquierda** va de abajo arriba, del **Pin 1 (GND)** al **Pin 13 (TX0)**, y la **columna derecha** de arriba abajo, del **Pin 14 (EN)** al **Pin 26 (LINK)**. En la columna izquierda están el conector de programación (`TX0`, `RX0`, `IO0`, `GND`) y los pines de los botones; en la derecha, la alimentación (`5V`, `3V3`, `GND`) y el I2C del OLED (`CFG`/IO32 y `485_EN`/IO33).

![Esquema de conexiones](docs/wiring-schematic.png)

*Esquema completo: [`docs/wiring-schematic.svg`](docs/wiring-schematic.svg). Los pines se identifican por la etiqueta serigrafiada (GPIO).*

| Etiqueta (Silk) | Componente Destino | Tipo de Conexión / Resistencia Requerida |
| --- | --- | --- |
| `5V` | **Línea de Alimentación Definitiva** | Entrada de 5 V DC (≥ 1 A). Única entrada de alimentación, también al flashear. |
| `GND` | Masa Común (fuente, OLED, botones, USB-TTL) | **Punto de tierra unificado del circuito** |
| `3V3` | Pantalla OLED — **VCC** y pull-up de IO39 | Salida del regulador de la placa. **No** se conecta al 3V3 del USB-TTL. |
| `CFG (IO32)` | Pantalla OLED — Pin **SCL** | Línea de reloj síncrono I2C |
| `485_EN (IO33)` | Pantalla OLED — Pin **SDA** | Línea de datos bidireccional I2C |
| `IO4` | Pulsador Físico — **Botón OK** | Pull-Up interno por software; el otro extremo a GND. |
| `IO14` | Pulsador Físico — **Botón BACK** | Pull-Up interno por software; el otro extremo a GND. |
| `IO15` | Pulsador Físico — **Botón MÁS (+)** | Pull-Up interno por software; el otro extremo a GND. |
| `IO39` | Pulsador Físico — **Botón MENOS (-)** | **⚠️ REQUIERE RESISTENCIA EXTERNA PULL-UP (10 kΩ) a 3V3** (pin *Input Only*). |
| `EN` | Pulsador Físico — **Reset** | Conectar a GND para resetear. |
| `IO0` | Pulsador Físico — **BOOT** | A GND solo para flashear por USB-TTL. |

### 💾 Flasheo de emergencia por USB-TTL (Puerto Serie de Depuración)

La WT32-ETH01 **no tiene USB ni chip USB-serie**, por eso la carga por cable necesita un adaptador USB-TTL externo (ej: CH341T o CP2102). En uso normal **no hace falta**: las actualizaciones se hacen por OTA o desde la pestaña Firmware de la web, y la configuración inicial por el portal WiFi. El cable queda solo como **rescate de emergencia** (primera carga o placa colgada).

Decisiones de diseño:

* **Conector USB-TTL de 3 pines:** `TX0`, `RX0` y `GND`. **No** se cablean el 3V3 ni el 5V del adaptador.
* **La placa se alimenta siempre por su entrada de 5 V**, también al flashear. Para programar hacen falta, por tanto, la alimentación de 5 V y el USB-TTL conectados.
* **Botón BOOT físico** entre `IO0` y `GND` (en el prototipo, un pulsador en la protoboard).

Conexiones: `TX0` → **RX** del adaptador, `RX0` → **TX** del adaptador, `GND` común.

**Procedimiento:** mantener BOOT pulsado, pulsar y soltar RESET, soltar BOOT, flashear, y volver a pulsar RESET para arrancar.

```
               +-------------------+
               |   WIFI ANTENNA    |
               +-------------------+
         TX0  [13] o           o [14]  EN
         RX0  [12] o           o [15]  GND
         IO0  [11] o           o [16]  3V3
         GND  [10] o           o [17]  EN
        IO39  [09] o   ESP32   o [18]  CFG
        IO36  [08] o    ETH    o [19]  485_EN
        IO15  [07] o   RS485   o [20]  RXD
        IO14  [06] o           o [21]  TXD
        IO12  [05] o           o [22]  GND
        IO35  [04] o           o [23]  3V3
         IO4  [03] o           o [24]  GND
         IO2  [02] o           o [25]  5V
         GND  [01] o           o [26]  LINK
               +-------------------+
               |     ETH0 PORT     |
               +-------------------+
```

> ℹ️ Dibujo verificado sobre la placa real (v1.4, cara trasera, RJ45 abajo). El pin 4, que figuraba como `IO30` (un GPIO que no existe en el ESP32), es **IO35**. En esta placa la serigrafía de algunos pines es difícil de leer: `IO35` (pin 4) e `IO36` (pin 8) se han identificado por descarte (IO33 ya sale por `485_EN` y el módulo no expone IO37/IO38). `IO35`, `IO36` e `IO39` son solo entrada y no tienen pull-up interno; el firmware solo usa `IO39`. Los pines `EN` de los pines 14 y 17 son ambos el reset. La tabla de arriba va por etiqueta GPIO y es la referencia para cablear.


> ⚠️ **REGLA DE ORO DE SEGURIDAD ELÉCTRICA:** No conectes nunca el 3V3 (ni el 5V) del adaptador USB-TTL a la placa: solo TX, RX y GND. La placa se alimenta exclusivamente por su entrada de 5 V. Unir dos fuentes de alimentación puede dañar el puerto USB del ordenador o el regulador del ESP32.

---

## 🧙 Configuración Inicial — Modo Setup

A partir de la versión 5.0.0 el dispositivo incluye un **asistente de configuración inicial** que evita tener que editar `secrets.h` y recompilar para cada instalación nueva. En la versión 6.0-0 el portal de setup también está disponible en los tres idiomas soportados.

### ¿Cómo funciona?

El firmware almacena una variable `runSetup` en la memoria no volátil (NVS) del ESP32:

| `runSetup` en NVS | Qué ocurre al arrancar |
|:-:|---|
| `true` (o no existe) | Entra en **Modo Setup** |
| `false` | Arranca en **Modo Proxy** normal |

Cuando la NVS está vacía (dispositivo recién flasheado o flash borrada), `runSetup` no existe y el dispositivo entra en Modo Setup automáticamente.

---

### Qué hace el Modo Setup

Al entrar en Modo Setup el ESP32:

1. Levanta un **punto de acceso WiFi abierto** con el nombre `modbusproxy-6.4-0` (sin contraseña).
2. Asigna la IP `192.168.1.1` a su propia interfaz.
3. Cualquier dispositivo que se conecte a esa WiFi y abra un navegador es **redirigido automáticamente** a la página de configuración (portal cautivo — funciona igual que los WiFi de hoteles).
4. El asistente permite configurar:
   - Tipo de conexión: WiFi o Ethernet
   - Escaneo de redes WiFi visibles con indicador de señal
   - DHCP o IP estática (con IP, máscara, gateway y DNS)
   - IP y puerto del servidor Modbus (EMMA / inversor)
5. Al pulsar **Guardar**, los valores se escriben en la NVS, `runSetup` se pone a `false` y el dispositivo **reinicia en modo proxy** normal.

> La pantalla OLED muestra el nombre del AP y la IP `192.168.1.1` mientras el Modo Setup está activo.

---

### Recuperar el Modo Setup (Factory Reset)

Si el dispositivo ya está configurado pero necesitas volver al asistente — porque cambiaste de red, olvidaste la IP, o quieres reconfigurarlo desde cero — tienes tres opciones:

---

#### Opción A — Factory Reset desde la web *(la más fácil)*

Si todavía tienes acceso a la interfaz web del proxy:

1. Abre `http://<IP_del_proxy>/config` en el navegador.
2. Baja hasta la sección **Zona de Peligro**.
3. Pulsa **Factory Reset (Entrar en Modo Setup)** y confirma.
4. El dispositivo reinicia y levanta el AP `modbusproxy-6.4-0`.

---

#### Opción B — Script de flasheo `flash.py` *(con PlatformIO)*

El repositorio incluye el script `flash.py` en la raíz del proyecto. Compila, flashea y opcionalmente borra la NVS para forzar Modo Setup, todo en un solo paso.

**Requisitos:** Python 3 y PlatformIO instalados.

```bash
python flash.py
```

El script pregunta interactivamente:

```
╔══════════════════════════════════════════╗
║     FLASH — Proxy Modbus (USB)           ║
╚══════════════════════════════════════════╝
  Entorno : esp32_usb

¿Forzar modo Setup tras el flash? (s/N):
```

- **N (por defecto):** flashea el firmware conservando la NVS. El dispositivo arranca con la configuración guardada.
- **s:** flashea el firmware y borra la partición NVS. El dispositivo entra en Modo Setup al arrancar.

> Para cambiar el entorno de compilación: `python flash.py -e PROD_ota`

---

#### Opción C — Borrado manual con Arduino IDE *(sin PlatformIO)*

Arduino IDE no incluye el script `flash.py`, pero puedes conseguir el mismo resultado en dos pasos:

**Paso 1 — Borrar la flash completa desde Arduino IDE:**

En Arduino IDE 2.x, con la placa ESP32 seleccionada y el puerto conectado:

```
Herramientas > Erase Flash > All Flash Contents
```

Esto borra el firmware **y** la NVS. El dispositivo quedará en blanco.

**Paso 2 — Flashear el firmware:**

Abre el proyecto y pulsa **Subir** (Upload) normalmente. Como la NVS está vacía, `runSetup` no existe y el dispositivo entra en Modo Setup.

---

**Alternativa: borrar solo la NVS con esptool** *(sin borrar el firmware)*

Si quieres borrar únicamente la NVS sin tocar el firmware, puedes usar `esptool.py` directamente desde la línea de comandos. Esta herramienta viene incluida con el paquete de placas ESP32 de Arduino IDE.

```bash
esptool.py --port <PUERTO> erase_region 0x9000 0x5000
```

Sustituye `<PUERTO>` por el puerto serie de tu ESP32:
- Windows: `COM3`, `COM4`, etc.
- Linux / macOS: `/dev/ttyUSB0`, `/dev/cu.usbserial-xxxx`, etc.

La ubicación de `esptool.py` según el sistema operativo:

| SO | Ruta habitual |
|---|---|
| Windows | `%LOCALAPPDATA%\Arduino15\packages\esp32\tools\esptool_py\<ver>\esptool.exe` |
| macOS | `~/Library/Arduino15/packages/esp32/tools/esptool_py/<ver>/esptool.py` |
| Linux | `~/.arduino15/packages/esp32/tools/esptool_py/<ver>/esptool.py` |

> Si tienes Python instalado también puedes usar: `python -m esptool --port <PUERTO> erase_region 0x9000 0x5000`

Tras ejecutar el comando, el dispositivo reinicia automáticamente y entra en Modo Setup.

---

### Variable `SETUP_NEEDED` para desarrolladores

En `src/proxy_operativo.hpp` existe la constante:

```cpp
// Cambia a true para que el proximo arranque entre en modo Setup.
// Solo afecta a dispositivos sin NVS configurada (virgen o borrada).
const bool SETUP_NEEDED = false;
```

Si la pones a `true` y borras la NVS antes de flashear (o usas `flash.py` con la opción de forzar Setup), el dispositivo entrará en Modo Setup. Una vez que el usuario completa la configuración, `runSetup` se escribe a `false` en la NVS y el dispositivo arranca normalmente en los siguientes reinicios — aunque `SETUP_NEEDED` siga siendo `true` en el código.

---

## 🌍 Soporte Multilingüe (i18n)

A partir de la versión 6.0-0, la interfaz web del proxy es completamente multilingüe. El idioma se selecciona desde la página de Configuración del dispositivo (`/config`) y se guarda de forma persistente en la NVS del ESP32.

### Idiomas disponibles

| Código | Idioma | Archivo |
|---|---|---|
| `es` | Español (por defecto) | `src/i18n/es.hpp` |
| `en` | English | `src/i18n/en.hpp` |
| `de` | Deutsch | `src/i18n/de.hpp` |

### Arquitectura técnica

Toda la lógica i18n se concentra en `src/i18n/`:

| Archivo | Propósito |
|---|---|
| `strings.hpp` | Define el struct `LangStrings` con todos los campos que debe rellenar cada idioma |
| `es.hpp` / `en.hpp` / `de.hpp` | Una instancia `static const LangStrings LANG_XX` por idioma, almacenada en flash |
| `i18n.hpp` | Incluye los tres idiomas, define el puntero activo `L` y la función `i18nInit(lang)` |

En el arranque, `loadConfig()` lee la clave `"lang"` de la NVS y llama a `i18nInit(cfg.lang)`, que ajusta el puntero global `L` al struct correcto. Todos los handlers web usan `L->campo` para obtener el texto traducido.

### Añadir un idioma nuevo

1. Crea `src/i18n/fr.hpp` (o el código ISO del idioma) copiando la estructura de `en.hpp`.
2. Cambia el nombre del struct a `LANG_FR` y traduce todos los campos.
3. En `src/i18n/i18n.hpp`:
   - Añade `#include "fr.hpp"`.
   - Añade `else if (strncmp(lang, "fr", 2) == 0) L = &LANG_FR;` en `i18nInit()`.
4. En `src/proxy_operativo.hpp`, añade la opción `fr` en el `<select>` de idioma de `handleWebConfig()` y valídala en `handleWebConfigSave()`.
5. Compila y prueba.

No hace falta tocar ningún handler web ni la lógica del proxy. El contrato completo de campos requeridos está en `src/i18n/strings.hpp`.

---

## ⚠️ Aviso legal y responsabilidad

Este proyecto es software libre desarrollado y probado en un entorno doméstico particular con equipos Huawei EMMA y SUN2000 específicos. Se publica con la esperanza de que sea útil, pero **sin ninguna garantía de ningún tipo**.

- El autor no se hace responsable de daños en tus equipos, pérdida de datos, interrupciones del suministro eléctrico, baneos de dispositivos Huawei, ni de ningún otro perjuicio derivado del uso de este firmware.
- **Úsalo bajo tu propia responsabilidad.** Asegúrate de entender qué hace el código antes de desplegarlo en un entorno de producción o en instalaciones fotovoltaicas reales.
- Este software no está afiliado ni respaldado por Huawei Technologies Co., Ltd.
- Los nombres Huawei, EMMA, SUN2000 y SmartGuard son marcas registradas de sus respectivos propietarios.

---

## 📄 Licencia

Copyright (C) 2024 mcamposv

Este programa es software libre: puedes redistribuirlo y/o modificarlo bajo los términos de la **GNU General Public License** publicada por la Free Software Foundation, en su versión 3 o (a tu elección) cualquier versión posterior.

Este programa se distribuye con la esperanza de que sea útil, pero **SIN NINGUNA GARANTÍA**; ni siquiera la garantía implícita de COMERCIABILIDAD o IDONEIDAD PARA UN PROPÓSITO PARTICULAR. Consulta la GNU General Public License para más detalles.

Deberías haber recibido una copia de la GNU General Public License junto con este programa. Si no, consulta <https://www.gnu.org/licenses/>.

---
