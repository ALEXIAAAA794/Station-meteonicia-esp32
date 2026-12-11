#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <DHT.h>
#include <time.h>
#include <esp_mac.h>
#include <math.h>

static const char* PROTOCOL_VERSION = "1.0";
static const int DHT_PIN = 4;
static const int DHT_TYPE = DHT11;
static const int BUTTON_PIN = 27;

static const int TEMPERATURE_LED_PINS[3] = {16, 17, 18}; // blue, green, red
static const int HUMIDITY_LED_PINS[3] = {19, 21, 22};    // blue, green, red
static const int ALL_LED_PINS[6] = {16, 17, 18, 19, 21, 22};

static const uint32_t DEFAULT_INTERVAL_S = 60;
static const uint32_t MIN_INTERVAL_S = 5;
static const uint32_t MAX_INTERVAL_S = 3600;
static const uint32_t WIFI_RETRY_MS = 5000;
static const uint32_t WIFI_TIMEOUT_MS = 20000;
static const uint32_t MQTT_RETRY_MS = 5000;
static const uint32_t MQTT_PORTAL_DELAY_MS = 60000;
static const uint32_t JOIN_RETRY_MS = 30000;
static const uint32_t BUTTON_DEBOUNCE_MS = 35;
static const uint32_t RESET_HOLD_MS = 5000;
static const uint32_t LED_BLINK_MS = 250;
static const uint32_t IDENTIFY_DURATION_MS = 10000;
static const uint32_t TIME_RETRY_MS = 30000;
static const time_t MIN_VALID_EPOCH = 1767225600; // 2026-01-01T00:00:00Z

struct StoredConfig {
  char wifiName[33];
  char wifiPassword[64];
  char hubAddress[64];
  uint16_t hubPort;
  char name[33];
  char location[33];
  uint32_t intervalS;
};

enum AdmissionState {
  ADMISSION_WAITING,
  ADMISSION_ACCEPTED,
  ADMISSION_REFUSED,
  ADMISSION_SUSPENDED
};

WebServer webServer(80);
Preferences preferences;
WiFiClient networkClient;
PubSubClient mqttClient(networkClient);
DHT dht(DHT_PIN, DHT_TYPE);

StoredConfig stationConfig = {};
String stationId;
String topicRequest;
String topicAdmission;
String topicConfig;
String topicAvailability;
String topicMeasurements;
String topicCommand;

bool configurationLoaded = false;
bool portalActive = false;
bool wifiAttemptActive = false;
bool wifiWasConnected = false;
bool ntpStarted = false;
bool timeWasAnnounced = false;
bool measurementValid = false;
bool identifyActive = false;
bool buttonActive = false;
bool warningLedsOn = false;
bool statusOverlayActive = false;

AdmissionState admissionState = ADMISSION_WAITING;

float lastTemperature = NAN;
float lastHumidity = NAN;

unsigned long wifiAttemptStarted = 0;
unsigned long nextWifiAttempt = 0;
unsigned long nextMqttAttempt = 0;
unsigned long brokerFailureStarted = 0;
unsigned long nextJoinRequest = 0;
unsigned long nextMeasurement = 0;
unsigned long nextTimeRetry = 0;
unsigned long buttonChangeAt = 0;
unsigned long buttonPressStarted = 0;
unsigned long lastWarningToggle = 0;
unsigned long identifyUntil = 0;
unsigned long lastIdentifyToggle = 0;
unsigned long lastStatusOverlay = 0;
unsigned long statusOverlayStarted = 0;

bool lastButtonReading = HIGH;
bool stableButtonState = HIGH;
bool identifyLedsOn = false;
uint8_t statusPulseCount = 0;
bool statusPulseLedsOn = false;

const char setupPage[] PROGMEM = R"rawliteral(
<!doctype html>
<html lang="en">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>Station setup</title>
  <style>
    body { font-family: sans-serif; max-width: 32rem; margin: 1.5rem auto; padding: 0 1rem; color: #17232c; }
    label { display: block; margin-top: 1rem; font-weight: 600; }
    input { box-sizing: border-box; width: 100%; padding: 0.75rem; margin-top: 0.35rem; font: inherit; }
    button { margin-top: 1.25rem; padding: 0.8rem 1rem; font: inherit; }
  </style>
</head>
<body>
  <h1>Station setup</h1>
  <form method="post" action="/save">
    <label>Wi-Fi network name
      <input name="wifi_name" maxlength="32" required>
    </label>
    <label>Wi-Fi password
      <input name="wifi_password" type="password" maxlength="63" required>
    </label>
    <label>Hub address
      <input name="hub_address" maxlength="63" required>
    </label>
    <label>Hub port
      <input name="hub_port" type="number" min="1" max="65535" required>
    </label>
    <label>Station name
      <input name="name" maxlength="32" required>
    </label>
    <label>Location
      <input name="location" maxlength="32" required>
    </label>
    <button type="submit">Save settings</button>
  </form>
</body>
</html>
)rawliteral";

bool timeReached(unsigned long now, unsigned long target) {
  return static_cast<int32_t>(now - target) >= 0;
}

void turnAllLedsOff() {
  for (int i = 0; i < 6; i++) {
    digitalWrite(ALL_LED_PINS[i], LOW);
  }
}

void writeRangeLeds() {
  turnAllLedsOff();
  if (!measurementValid) {
    return;
  }

  if (lastTemperature < 15.0f) {
    digitalWrite(TEMPERATURE_LED_PINS[0], HIGH);
  } else if (lastTemperature < 25.0f) {
    digitalWrite(TEMPERATURE_LED_PINS[1], HIGH);
  } else {
    digitalWrite(TEMPERATURE_LED_PINS[2], HIGH);
  }

  if (lastHumidity < 40.0f) {
    digitalWrite(HUMIDITY_LED_PINS[0], HIGH);
  } else if (lastHumidity < 60.0f) {
    digitalWrite(HUMIDITY_LED_PINS[1], HIGH);
  } else {
    digitalWrite(HUMIDITY_LED_PINS[2], HIGH);
  }
}

void setPairLeds(int pinA, int pinB, bool enabled) {
  digitalWrite(pinA, enabled ? HIGH : LOW);
  digitalWrite(pinB, enabled ? HIGH : LOW);
}

void updateLedDisplay() {
  unsigned long now = millis();

  if (buttonActive) {
    if (now - lastWarningToggle >= LED_BLINK_MS) {
      lastWarningToggle = now;
      warningLedsOn = !warningLedsOn;
    }
    for (int i = 0; i < 6; i++) {
      digitalWrite(ALL_LED_PINS[i], warningLedsOn ? HIGH : LOW);
    }
    return;
  }

  if (identifyActive) {
    if (timeReached(now, identifyUntil)) {
      identifyActive = false;
      writeRangeLeds();
      return;
    }
    if (now - lastIdentifyToggle >= LED_BLINK_MS) {
      lastIdentifyToggle = now;
      identifyLedsOn = !identifyLedsOn;
    }
    for (int i = 0; i < 6; i++) {
      digitalWrite(ALL_LED_PINS[i], identifyLedsOn ? HIGH : LOW);
    }
    return;
  }
  // Keep the sensor range visible in every network/setup state. Previously,
  // setup and connection-status animations overrode the temperature LEDs.
  writeRangeLeds();
}

bool containsControlCharacters(const String& value) {
  for (unsigned int i = 0; i < value.length(); i++) {
    if (value[i] < 0x20 || value[i] == 0x7f) {
      return true;
    }
  }
  return false;
}

bool copyTextField(const String& value, char* destination,
                   size_t destinationSize, size_t maximumBytes) {
  size_t byteLength = value.length();
  if (byteLength == 0 || byteLength > maximumBytes ||
      byteLength >= destinationSize) {
    return false;
  }

  memcpy(destination, value.c_str(), byteLength);
  destination[byteLength] = '\0';
  return true;
}

bool configIsUsable(const StoredConfig& config) {
  return config.wifiName[0] != '\0' &&
         config.wifiPassword[0] != '\0' &&
         config.hubAddress[0] != '\0' &&
         config.hubPort > 0 &&
         config.name[0] != '\0' &&
         config.location[0] != '\0' &&
         config.intervalS >= MIN_INTERVAL_S &&
         config.intervalS <= MAX_INTERVAL_S;
}

bool loadStoredConfig() {
  preferences.begin("station", true);
  size_t configSize = preferences.getBytesLength("config");
  bool loaded = false;

  if (configSize == sizeof(StoredConfig)) {
    loaded = preferences.getBytes("config", &stationConfig,
                                  sizeof(StoredConfig)) == sizeof(StoredConfig);
  }

  preferences.end();

  if (loaded && stationConfig.intervalS == 0) {
    stationConfig.intervalS = DEFAULT_INTERVAL_S;
  }

  configurationLoaded = loaded && configIsUsable(stationConfig);
  return configurationLoaded;
}

bool saveStoredConfig(const StoredConfig& config) {
  preferences.begin("station", false);
  size_t bytesWritten = preferences.putBytes("config", &config,
                                              sizeof(StoredConfig));
  preferences.end();

  if (bytesWritten != sizeof(StoredConfig)) {
    Serial.println("Failed to save station configuration.");
    return false;
  }

  stationConfig = config;
  configurationLoaded = configIsUsable(stationConfig);
  return configurationLoaded;
}

void buildStationIdentity() {
  uint8_t mac[6] = {};
  esp_read_mac(mac, ESP_MAC_WIFI_STA);

  char idBuffer[13];
  snprintf(idBuffer, sizeof(idBuffer),
           "%02x%02x%02x%02x%02x%02x",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

  stationId = String(idBuffer);
  String topicRoot = "weather/stations/" + stationId + "/";
  topicRequest = topicRoot + "request";
  topicAdmission = topicRoot + "admission";
  topicConfig = topicRoot + "config";
  topicAvailability = topicRoot + "availability";
  topicMeasurements = topicRoot + "measurements";
  topicCommand = topicRoot + "command";
}

void sendSetupError(int statusCode, const String& message) {
  webServer.send(statusCode, "text/plain", message);
}

void handleSaveSettings() {
  StoredConfig candidate = {};
  candidate.intervalS = DEFAULT_INTERVAL_S;

  String wifiName = webServer.arg("wifi_name");
  String wifiPassword = webServer.arg("wifi_password");
  String hubAddress = webServer.arg("hub_address");
  String hubPortText = webServer.arg("hub_port");
  String stationName = webServer.arg("name");
  String location = webServer.arg("location");

  if (!webServer.hasArg("wifi_name") || wifiName.length() == 0) {
    sendSetupError(400, "Enter the Wi-Fi network name.");
    return;
  }
  if (!webServer.hasArg("wifi_password") || wifiPassword.length() == 0) {
    sendSetupError(400, "Enter the Wi-Fi password.");
    return;
  }
  if (!webServer.hasArg("hub_address") || hubAddress.length() == 0) {
    sendSetupError(400, "Enter the hub address.");
    return;
  }
  if (!webServer.hasArg("hub_port") || hubPortText.length() == 0) {
    sendSetupError(400, "Enter the hub port.");
    return;
  }
  if (!webServer.hasArg("name") || stationName.length() == 0) {
    sendSetupError(400, "Enter the station name.");
    return;
  }
  if (!webServer.hasArg("location") || location.length() == 0) {
    sendSetupError(400, "Enter the station location.");
    return;
  }

  for (unsigned int i = 0; i < hubPortText.length(); i++) {
    if (hubPortText[i] < '0' || hubPortText[i] > '9') {
      sendSetupError(400, "Hub port must contain digits only.");
      return;
    }
  }

  long hubPortValue = hubPortText.toInt();
  if (hubPortValue != 1883) {
    sendSetupError(400, "Protocol v1.0 requires hub port 1883.");
    return;
  }

  if (!copyTextField(wifiName, candidate.wifiName,
                     sizeof(candidate.wifiName), 32)) {
    sendSetupError(400, "Wi-Fi name must be 1 to 32 UTF-8 bytes.");
    return;
  }
  if (!copyTextField(wifiPassword, candidate.wifiPassword,
                     sizeof(candidate.wifiPassword), 63)) {
    sendSetupError(400, "Wi-Fi password must be 1 to 63 bytes.");
    return;
  }
  if (!copyTextField(hubAddress, candidate.hubAddress,
                     sizeof(candidate.hubAddress), 63)) {
    sendSetupError(400, "Hub address must be 1 to 63 bytes.");
    return;
  }
  if (containsControlCharacters(stationName) ||
      !copyTextField(stationName, candidate.name,
                     sizeof(candidate.name), 32)) {
    sendSetupError(400, "Station name must be 1 to 32 UTF-8 bytes.");
    return;
  }
  if (containsControlCharacters(location) ||
      !copyTextField(location, candidate.location,
                     sizeof(candidate.location), 32)) {
    sendSetupError(400, "Location must be 1 to 32 UTF-8 bytes.");
    return;
  }

  candidate.hubPort = static_cast<uint16_t>(hubPortValue);

  if (!saveStoredConfig(candidate)) {
    sendSetupError(500, "Could not save settings. Please retry.");
    return;
  }

  webServer.send(200, "text/plain",
              "Settings saved. The station is restarting.");
  delay(600);
  ESP.restart();
}

void startConfigurationPortal() {
  if (portalActive) {
    return;
  }

  if (WiFi.status() == WL_CONNECTED && configurationLoaded) {
    WiFi.mode(WIFI_AP_STA);
  } else {
    WiFi.mode(WIFI_AP);
  }

  String accessPointName = "station-" + stationId.substring(6);
  if (!WiFi.softAP(accessPointName.c_str())) {
    Serial.println("Failed to start configuration access point.");
    return;
  }

  webServer.on("/", HTTP_GET, []() {
    webServer.send_P(200, "text/html", setupPage);
  });
  webServer.on("/save", HTTP_POST, handleSaveSettings);
  webServer.onNotFound([]() {
    webServer.sendHeader("Location", "http://192.168.4.1/");
    webServer.send(302, "text/plain", "");
  });
  webServer.begin();
  portalActive = true;

  Serial.println("Configuration portal started.");
  Serial.print("Network name: ");
  Serial.println(accessPointName);
  Serial.print("Open this address: http://");
  Serial.println(WiFi.softAPIP());
}

void beginWiFiAttempt() {
  if (!configurationLoaded) {
    startConfigurationPortal();
    return;
  }

  WiFi.mode(portalActive ? WIFI_AP_STA : WIFI_STA);
  WiFi.begin(stationConfig.wifiName, stationConfig.wifiPassword);
  wifiAttemptActive = true;
  wifiAttemptStarted = millis();
  nextWifiAttempt = wifiAttemptStarted + WIFI_RETRY_MS;

  Serial.println("Connecting to saved Wi-Fi.");
}

void startNtpSync() {
  configTime(0, 0, stationConfig.hubAddress, "pool.ntp.org");
  ntpStarted = true;
  nextTimeRetry = millis() + TIME_RETRY_MS;
  Serial.println("Requesting UTC time from the hub, then pool.ntp.org.");
}

bool timeIsValid() {
  return time(nullptr) >= MIN_VALID_EPOCH;
}

bool formatUtcTimestampAt(time_t now, char* destination, size_t destinationSize) {
  if (now < MIN_VALID_EPOCH) {
    return false;
  }

  struct tm utcTime;
  if (gmtime_r(&now, &utcTime) == nullptr) {
    return false;
  }

  return strftime(destination, destinationSize,
                  "%Y-%m-%dT%H:%M:%SZ", &utcTime) == 20;
}

void publishRequest() {
  if (!mqttClient.connected()) {
    return;
  }

  StaticJsonDocument<200> document;
  document["protocol"] = PROTOCOL_VERSION;
  document["name"] = stationConfig.name;
  document["location"] = stationConfig.location;

  char payload[201];
  size_t payloadLength = serializeJson(document, payload, sizeof(payload));
  if (payloadLength == 0 || payloadLength > 200) {
    Serial.println("Join request is too large.");
    return;
  }

  if (mqttClient.publish(topicRequest.c_str(),
                         reinterpret_cast<const uint8_t*>(payload),
                         payloadLength, false)) {
    Serial.println("Join request published.");
  } else {
    Serial.println("Join request publish failed.");
  }

  nextJoinRequest = millis() + JOIN_RETRY_MS;
}

void publishAvailability(const char* state, bool retained) {
  if (!mqttClient.connected()) {
    return;
  }

  char payload[32];
  snprintf(payload, sizeof(payload), "{\"state\":\"%s\"}", state);
  mqttClient.publish(topicAvailability.c_str(), payload, retained);
}

void publishMeasurement(float temperature, float humidity, time_t measuredAt) {
  if (!mqttClient.connected() ||
      admissionState != ADMISSION_ACCEPTED ||
      !timeIsValid()) {
    return;
  }

  char timestamp[21];
  if (!formatUtcTimestampAt(measuredAt, timestamp, sizeof(timestamp))) {
    Serial.println("Measurement not published: invalid time.");
    return;
  }

  float roundedTemperature = roundf(temperature * 10.0f) / 10.0f;
  float roundedHumidity = roundf(humidity * 10.0f) / 10.0f;

  StaticJsonDocument<200> document;
  document["temperature_c"] = roundedTemperature;
  document["humidity_pct"] = roundedHumidity;
  document["timestamp"] = timestamp;

  char payload[201];
  size_t payloadLength = serializeJson(document, payload, sizeof(payload));
  if (payloadLength == 0 || payloadLength > 200) {
    Serial.println("Measurement payload is too large.");
    return;
  }

  if (!mqttClient.publish(topicMeasurements.c_str(),
                          reinterpret_cast<const uint8_t*>(payload),
                          payloadLength, false)) {
    Serial.println("Measurement publish failed.");
  }
}

void takeMeasurement() {
  float humidity = dht.readHumidity();
  float temperature = dht.readTemperature();
  time_t measuredAt = time(nullptr);

  if (isnan(humidity) || isnan(temperature) ||
      temperature < -20.0f || temperature > 60.0f ||
      humidity < 0.0f || humidity > 100.0f) {
    measurementValid = false;
    lastTemperature = NAN;
    lastHumidity = NAN;
    writeRangeLeds();
    Serial.println("DHT11 reading invalid. No range LED or measurement.");
    return;
  }

  lastTemperature = roundf(temperature * 10.0f) / 10.0f;
  lastHumidity = roundf(humidity * 10.0f) / 10.0f;
  measurementValid = true;
  writeRangeLeds();

  Serial.print("Temperature: ");
  Serial.print(lastTemperature, 1);
  Serial.println(" C");

  Serial.print("Humidity: ");
  Serial.print(lastHumidity, 1);
  Serial.println(" %");

  publishMeasurement(lastTemperature, lastHumidity, measuredAt);
}

void saveHubConfig(const char* name, const char* location,
                   uint32_t intervalSeconds) {
  StoredConfig candidate = stationConfig;

  if (containsControlCharacters(String(name)) ||
      containsControlCharacters(String(location)) ||
      !copyTextField(String(name), candidate.name,
                     sizeof(candidate.name), 32) ||
      !copyTextField(String(location), candidate.location,
                     sizeof(candidate.location), 32)) {
    Serial.println("Hub configuration rejected: invalid text length.");
    return;
  }

  if (intervalSeconds < MIN_INTERVAL_S ||
      intervalSeconds > MAX_INTERVAL_S) {
    Serial.println("Hub configuration rejected: invalid interval.");
    return;
  }

  uint32_t previousInterval = stationConfig.intervalS;
  candidate.intervalS = intervalSeconds;

  if (!saveStoredConfig(candidate)) {
    return;
  }

  if (intervalSeconds != previousInterval) {
    nextMeasurement = millis() + intervalSeconds * 1000UL;
  }

  Serial.println("Hub configuration applied and saved.");
}

bool parseJsonObject(const uint8_t* payload, unsigned int length,
                     StaticJsonDocument<512>& document) {
  if (length == 0 || length > 200) {
    return false;
  }

  DeserializationError error = deserializeJson(document, payload, length);
  if (error || !document.is<JsonObject>()) {
    return false;
  }

  return true;
}

void reportInvalidMessage(const String& topicName) {
  Serial.print("Non-conforming hub message ignored on ");
  Serial.println(topicName);
}

void handleMqttMessage(char* topic, uint8_t* payload,
                       unsigned int length) {
  String topicName(topic);
  if (length == 0) {
    return;
  }

  StaticJsonDocument<512> document;
  if (!parseJsonObject(payload, length, document)) {
    reportInvalidMessage(topicName);
    return;
  }

  if (topicName == topicConfig) {
    if (document.size() != 3 ||
        !document["name"].is<const char*>() ||
        !document["location"].is<const char*>() ||
        !document["interval_s"].is<uint32_t>()) {
      reportInvalidMessage(topicName);
      return;
    }

    uint32_t intervalSeconds = document["interval_s"].as<uint32_t>();
    saveHubConfig(document["name"].as<const char*>(),
                  document["location"].as<const char*>(),
                  intervalSeconds);
    return;
  }

  if (topicName == topicAdmission) {
    if (document.size() != 1 ||
        !document["status"].is<const char*>()) {
      reportInvalidMessage(topicName);
      return;
    }

    const char* status = document["status"].as<const char*>();

    if (strcmp(status, "accepted") == 0) {
      admissionState = ADMISSION_ACCEPTED;
      Serial.println("Admission accepted.");
    } else if (strcmp(status, "refused") == 0) {
      admissionState = ADMISSION_REFUSED;
      Serial.println("Admission refused.");
    } else if (strcmp(status, "suspended") == 0) {
      admissionState = ADMISSION_SUSPENDED;
      Serial.println("Station suspended.");
    } else if (strcmp(status, "deleted") == 0) {
      admissionState = ADMISSION_WAITING;
      Serial.println("Station deleted. Requesting admission again.");
      publishRequest();
    } else {
      reportInvalidMessage(topicName);
    }
    return;
  }

  if (topicName == topicCommand) {
    if (document.size() != 1 ||
        !document["command"].is<const char*>()) {
      reportInvalidMessage(topicName);
      return;
    }

    const char* command = document["command"].as<const char*>();

    if (strcmp(command, "identify") == 0) {
      identifyActive = true;
      identifyUntil = millis() + IDENTIFY_DURATION_MS;
      lastIdentifyToggle = millis();
      identifyLedsOn = true;
      Serial.println("Identify command received.");
    } else if (strcmp(command, "reset") == 0) {
      Serial.println("Reset command received.");
      resetStation();
    } else {
      Serial.println("Unknown hub command ignored.");
    }
  }
}

void processMqttBriefly(unsigned long durationMs) {
  unsigned long startedAt = millis();
  while (millis() - startedAt < durationMs) {
    mqttClient.loop();
    delay(2);
  }
}

void handleMqttConnected() {
  mqttClient.subscribe(topicConfig.c_str(), 1);
  processMqttBriefly(60);

  mqttClient.subscribe(topicAdmission.c_str(), 1);
  processMqttBriefly(60);

  mqttClient.subscribe(topicCommand.c_str(), 1);
  processMqttBriefly(60);

  publishAvailability("online", true);
  publishRequest();

  brokerFailureStarted = 0;
  Serial.println("Connected to hub broker and subscribed.");
}

void tryMqttConnection() {
  unsigned long now = millis();
  if (WiFi.status() != WL_CONNECTED ||
      mqttClient.connected() ||
      !timeReached(now, nextMqttAttempt)) {
    return;
  }

  nextMqttAttempt = now + MQTT_RETRY_MS;

  mqttClient.setServer(stationConfig.hubAddress,
                       stationConfig.hubPort);
  mqttClient.setKeepAlive(15);
  mqttClient.setSocketTimeout(3);
  mqttClient.setBufferSize(256);
  mqttClient.setCallback(handleMqttMessage);

  const char* lastWillPayload = "{\"state\":\"offline\"}";
  bool connected = mqttClient.connect(
      stationId.c_str(),
      topicAvailability.c_str(),
      0,
      true,
      lastWillPayload);

  if (connected) {
    handleMqttConnected();
    return;
  }

  Serial.print("Hub connection failed. MQTT state: ");
  Serial.println(mqttClient.state());

  if (brokerFailureStarted == 0) {
    brokerFailureStarted = now;
  } else if (!portalActive &&
             now - brokerFailureStarted >= MQTT_PORTAL_DELAY_MS) {
    startConfigurationPortal();
  }
}

void updateWiFiConnection() {
  unsigned long now = millis();
  bool connected = WiFi.status() == WL_CONNECTED;

  if (connected && !wifiWasConnected) {
    wifiWasConnected = true;
    wifiAttemptActive = false;
    brokerFailureStarted = 0;
    Serial.println("Wi-Fi connected.");
    Serial.print("Station IP: ");
    Serial.println(WiFi.localIP());
    startNtpSync();
    nextMqttAttempt = now;
  } else if (!connected && wifiWasConnected) {
    wifiWasConnected = false;
    ntpStarted = false;
    if (mqttClient.connected()) {
      mqttClient.disconnect();
    }
    Serial.println("Wi-Fi lost. Retrying every 5 seconds.");
    nextWifiAttempt = now;
    wifiAttemptActive = false;
  }

  if (connected) {
    return;
  }

  if (wifiAttemptActive &&
      now - wifiAttemptStarted >= WIFI_TIMEOUT_MS) {
    wifiAttemptActive = false;
    Serial.println("Wi-Fi attempt timed out.");
    if (!portalActive) {
      startConfigurationPortal();
    }
    nextWifiAttempt = now + WIFI_RETRY_MS;
  }

  if (!wifiAttemptActive && timeReached(now, nextWifiAttempt)) {
    beginWiFiAttempt();
  }
}

void updateTimeSync() {
  if (WiFi.status() != WL_CONNECTED) {
    return;
  }

  time_t currentTime = time(nullptr);
  if (currentTime >= MIN_VALID_EPOCH) {
    if (!timeWasAnnounced) {
      struct tm utcTime;
      char timestamp[21];

      if (gmtime_r(&currentTime, &utcTime) != nullptr &&
          strftime(timestamp, sizeof(timestamp),
                   "%Y-%m-%dT%H:%M:%SZ", &utcTime) == 20) {
        Serial.print("UTC time: ");
        Serial.println(timestamp);
      }

      timeWasAnnounced = true;
    }
    return;
  }

  if (!ntpStarted || timeReached(millis(), nextTimeRetry)) {
    startNtpSync();
  }
}

void updateJoinRequests() {
  if (!mqttClient.connected() ||
      admissionState != ADMISSION_WAITING ||
      !timeReached(millis(), nextJoinRequest)) {
    return;
  }

  publishRequest();
}

void updateScheduledMeasurements() {
  unsigned long now = millis();
  if (!timeReached(now, nextMeasurement)) {
    return;
  }

  uint32_t interval = configurationLoaded
      ? stationConfig.intervalS
      : DEFAULT_INTERVAL_S;

  nextMeasurement = now + interval * 1000UL;
  takeMeasurement();
}

void updateButton() {
  unsigned long now = millis();
  bool currentReading = digitalRead(BUTTON_PIN);

  if (currentReading != lastButtonReading) {
    lastButtonReading = currentReading;
    buttonChangeAt = now;
  }

  if (now - buttonChangeAt >= BUTTON_DEBOUNCE_MS &&
      currentReading != stableButtonState) {
    stableButtonState = currentReading;

    if (stableButtonState == LOW) {
      buttonActive = true;
      buttonPressStarted = now;
      lastWarningToggle = now;
      warningLedsOn = true;
      Serial.println("Button pressed.");
    } else if (buttonActive) {
      buttonActive = false;
      warningLedsOn = false;
      Serial.println("Short press: taking a measurement.");
      takeMeasurement();
    }
  }

  if (buttonActive && now - buttonPressStarted >= RESET_HOLD_MS) {
    resetStation();
  }
}

void updateIdentifyState() {
  if (identifyActive && timeReached(millis(), identifyUntil)) {
    identifyActive = false;
    writeRangeLeds();
  }
}

void resetStation() {
  if (mqttClient.connected()) {
    publishAvailability("offline", true);
    mqttClient.loop();
    delay(50);
    mqttClient.disconnect();
  }

  WiFi.disconnect(true, true);
  WiFi.mode(WIFI_OFF);

  preferences.begin("station", false);
  preferences.clear();
  preferences.end();

  Serial.println("Station settings erased. Restarting in setup mode.");
  delay(250);
  ESP.restart();
}

void setup() {
  Serial.begin(115200);
  delay(300);

  for (int i = 0; i < 6; i++) {
    pinMode(ALL_LED_PINS[i], OUTPUT);
  }
  turnAllLedsOff();

  pinMode(BUTTON_PIN, INPUT_PULLUP);
  dht.begin();

  buildStationIdentity();
  Serial.print("Station ID: ");
  Serial.println(stationId);

  configurationLoaded = loadStoredConfig();
  nextMeasurement = millis();
  nextJoinRequest = millis();

  mqttClient.setCallback(handleMqttMessage);

  if (!configurationLoaded) {
    Serial.println("No complete configuration. Starting setup mode.");
    WiFi.mode(WIFI_AP);
    startConfigurationPortal();
    return;
  }

  Serial.println("Configuration loaded from flash.");
  beginWiFiAttempt();
}

void loop() {
  if (portalActive) {
    webServer.handleClient();
  }

  updateWiFiConnection();

  if (WiFi.status() == WL_CONNECTED) {
    updateTimeSync();
    tryMqttConnection();

    if (mqttClient.connected()) {
      mqttClient.loop();
    }
  }

  updateJoinRequests();
  updateScheduledMeasurements();
  updateButton();
  updateIdentifyState();
  updateLedDisplay();
}




