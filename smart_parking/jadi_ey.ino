#include <ESP32Servo.h>
#include <NewPing.h>
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>

// ====== TAMBAHAN UNTUK WIFI MANAGER ====
#include <WiFi.h>
#include <ESPAsyncWebServer.h>
#include <AsyncTCP.h>
#include <Preferences.h>   // pengganti LittleFS, lebih ringan untuk simpan SSID/Pass
#include <HTTPClient.h>    // untuk mengirim data slot parkir ke server PHP
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h> // agar pengiriman HTTP tidak memblokir loop() / pembacaan sensor

//====================================================
// KONFIGURASI
//====================================================

#define THRESHOLD 3
#define MAX_DIST 150

// Jeda waktu (ms) menunggu setelah sensor tidak lagi mendeteksi objek,
// sebelum palang benar-benar ditutup. Mencegah palang menutup terlalu
// cepat saat mobil masih dalam proses melintas.
#define DELAY_TUTUP 2000

#define TOTAL_SLOT 10

// ====== OLED ======
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_ADDR    0x3C

//======================
// PALANG keluar
//======================

#define TRIG_IN_1   13
#define ECHO_IN_1   12

#define TRIG_IN_2   14
#define ECHO_IN_2   27

#define SERVO_IN    18

//======================
// PALANG masuk
//======================

#define TRIG_OUT_1  26
#define ECHO_OUT_1  25

#define TRIG_OUT_2  33
#define ECHO_OUT_2  32

#define SERVO_OUT   19

//======================

#define BUKA   0
#define TUTUP  90

//====================================================
// OBJEK
//====================================================

Servo servoMasuk;
Servo servoKeluar;

NewPing in1(TRIG_IN_1, ECHO_IN_1, MAX_DIST);
NewPing in2(TRIG_IN_2, ECHO_IN_2, MAX_DIST);

NewPing out1(TRIG_OUT_1, ECHO_OUT_1, MAX_DIST);
NewPing out2(TRIG_OUT_2, ECHO_OUT_2, MAX_DIST);

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);

//====================================================
// VARIABEL
//====================================================

bool gateMasuk = false;
bool gateKeluar = false;

// ====== TAMBAHAN: untuk jeda sebelum menutup palang (non-blocking) ======
bool tungguTutupMasuk = false;
unsigned long waktuMulaiKosongMasuk = 0;

bool tungguTutupKeluar = false;
unsigned long waktuMulaiKosongKeluar = 0;

// jumlah kendaraan yang sedang parkir
int kendaraan = 0;

//====================================================
// ====== TAMBAHAN: VARIABEL & OBJEK WIFI MANAGER ======
//====================================================

AsyncWebServer server(80);
Preferences preferences; // penyimpan SSID/Password permanen (menggantikan file .txt di LittleFS)

const char* PARAM_SSID = "ssid";
const char* PARAM_PASS = "pass";

String wifiSSID;
String wifiPass;

const char* AP_SSID = "SMART-PARKING-MANAGER";
const unsigned long WIFI_TIMEOUT = 10000; // 10 detik

bool wifiModeSTA = false;

//====================================================
// ====== TAMBAHAN: KONFIGURASI SERVER DATABASE ======
//====================================================
// Ganti sesuai alamat server PHP kamu (dipisah biar gampang di-edit per bagian)
const char* RASPI_HOST = "10.160.59.163";                     // <-- GANTI dengan IP Raspberry Pi / laptop server
const int   RASPI_PORT = 80;
const char* RASPI_PATH = "/diorama/parking/simpen_data1.php";  // <-- sesuaikan lokasi file PHP di server

// Queue untuk mengirim nilai slot ke task terpisah (supaya loop() tidak menunggu HTTP)
QueueHandle_t queueSlot = NULL;

//====================================================
// ====== TAMBAHAN: HALAMAN HTML & CSS (DIGABUNG DI .ino) ======
//====================================================
// Disimpan di PROGMEM supaya tidak membebani RAM, hanya pakai flash.

const char wifiManagerHTML[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
  <title>Smart Parking - WiFi Setup</title>
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <style>
    html { font-family: Arial, Helvetica, sans-serif; text-align: center; }
    body { margin: 0; }
    .topnav { background-color: #0A1128; padding: 15px; }
    .topnav h1 { color: white; font-size: 1.5rem; margin: 0; }
    .content { padding: 5%; }
    .card { max-width: 350px; margin: 0 auto; background: white;
            box-shadow: 2px 2px 12px 1px rgba(140,140,140,.5);
            padding: 20px; border-radius: 8px; }
    label { font-size: 1.1rem; display: block; margin-top: 15px; text-align: left; }
    input[type=text], input[type=password] {
      width: 90%; padding: 10px; margin: 8px 0;
      border: 1px solid #ccc; border-radius: 4px;
    }
    input[type=submit] {
      border: none; color: #fff; background-color: #034078;
      padding: 12px 20px; margin-top: 15px; border-radius: 4px;
      font-size: 16px; cursor: pointer; width: 100%;
    }
    input[type=submit]:hover { background-color: #1282A2; }
  </style>
</head>
<body>
  <div class="topnav"><h1>Smart Parking - WiFi Setup</h1></div>
  <div class="content">
    <div class="card">
      <form action="/save" method="POST">
        <label for="ssid">Nama WiFi (SSID)</label>
        <input type="text" id="ssid" name="ssid" placeholder="Masukkan nama WiFi">

        <label for="pass">Password</label>
        <input type="password" id="pass" name="pass" placeholder="Masukkan password WiFi">

        <input type="submit" value="Simpan & Hubungkan">
      </form>
    </div>
  </div>
</body>
</html>
)rawliteral";

// ====== TAMBAHAN: Halaman Dashboard (tampil saat mode STA / sudah konek WiFi) ======
// Berisi tampilan slot parkir yang diperbagus + form untuk ubah SSID & Password WiFi.
const char dashboardHTML[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html>
<head>
  <title>Smart Parking System</title>
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <style>
    * { box-sizing: border-box; }
    body {
      margin: 0;
      font-family: 'Segoe UI', Arial, Helvetica, sans-serif;
      background: linear-gradient(135deg, #0A1128 0%, #1282A2 100%);
      min-height: 100vh;
      color: #0A1128;
    }
    .topnav {
      text-align: center;
      padding: 22px 10px 10px;
    }
    .topnav h1 {
      color: #ffffff;
      font-size: 1.6rem;
      margin: 0;
      letter-spacing: 0.5px;
    }
    .topnav p {
      color: #cfe8f0;
      font-size: 0.85rem;
      margin: 4px 0 0;
    }
    .wrapper {
      max-width: 420px;
      margin: 0 auto;
      padding: 15px 15px 40px;
    }
    .card {
      background: #ffffff;
      border-radius: 14px;
      box-shadow: 0 8px 20px rgba(0,0,0,0.25);
      padding: 22px;
      margin-bottom: 18px;
    }
    .slot-card { text-align: center; }
    .slot-card .label {
      font-size: 0.9rem;
      color: #777;
      text-transform: uppercase;
      letter-spacing: 1px;
      margin: 0 0 8px;
    }
    .big-number {
      font-size: 3.2rem;
      font-weight: 700;
      color: #034078;
      margin: 0;
      line-height: 1;
    }
    .sub {
      color: #999;
      margin: 6px 0 16px;
      font-size: 0.9rem;
    }
    .progress-bar {
      width: 100%;
      height: 14px;
      background: #eef2f5;
      border-radius: 10px;
      overflow: hidden;
    }
    .progress-fill {
      height: 100%;
      background: linear-gradient(90deg, #1282A2, #034078);
      border-radius: 10px;
      transition: width 0.4s ease;
    }
    .info-row {
      display: flex;
      justify-content: space-between;
      padding: 8px 0;
      border-bottom: 1px solid #f0f0f0;
      font-size: 0.92rem;
    }
    .info-row:last-child { border-bottom: none; }
    .info-row span:first-child { color: #888; }
    .info-row span:last-child { font-weight: 600; color: #0A1128; }
    .section-title {
      font-size: 1rem;
      font-weight: 600;
      color: #0A1128;
      margin: 0 0 14px;
    }
    label {
      font-size: 0.85rem;
      color: #555;
      display: block;
      margin-top: 12px;
      margin-bottom: 4px;
    }
    input[type=text], input[type=password] {
      width: 100%;
      padding: 11px;
      border: 1px solid #dde3e8;
      border-radius: 8px;
      font-size: 0.95rem;
      background: #f8fafb;
    }
    input[type=submit] {
      border: none;
      color: #fff;
      background-color: #034078;
      padding: 12px 20px;
      margin-top: 18px;
      border-radius: 8px;
      font-size: 15px;
      font-weight: 600;
      cursor: pointer;
      width: 100%;
      transition: background 0.3s;
    }
    input[type=submit]:hover { background-color: #1282A2; }
    .footer-note {
      text-align: center;
      color: #eaf3f6;
      font-size: 0.75rem;
      margin-top: 10px;
    }
  </style>
</head>
<body>
  <div class="topnav">
    <h1>🅿️ Smart Parking System</h1>
    <p>Dashboard Monitoring &amp; Konfigurasi</p>
  </div>

  <div class="wrapper">
    <div class="card slot-card">
      <p class="label">Slot Tersedia</p>
      <p class="big-number">%SLOT%</p>
      <p class="sub">dari %TOTAL% slot total</p>
      <div class="progress-bar">
        <div class="progress-fill" style="width:%PERSEN%%;"></div>
      </div>
    </div>

    <div class="card">
      <p class="section-title">Status Jaringan</p>
      <div class="info-row"><span>SSID</span><span>%SSID%</span></div>
      <div class="info-row"><span>IP Address</span><span>%IP%</span></div>
      <div class="info-row"><span>Sinyal</span><span>%RSSI% dBm</span></div>
    </div>

    <div class="card">
      <p class="section-title">Ubah WiFi</p>
      <form action="/save" method="POST">
        <label for="ssid">SSID Baru</label>
        <input type="text" id="ssid" name="ssid" placeholder="Nama WiFi" required>

        <label for="pass">Password Baru</label>
        <input type="password" id="pass" name="pass" placeholder="Password WiFi">

        <input type="submit" value="Simpan & Restart">
      </form>
    </div>
  </div>

  <p class="footer-note">Refresh browser untuk update data terbaru</p>
</body>
</html>
)rawliteral";

//====================================================
// ====== TAMBAHAN: KIRIM DATA SLOT KE DATABASE (NON-BLOCKING) ======
//====================================================
// Mengirim jumlah slot tersedia dalam bentuk TEKS BIASA (bukan JSON)
// ke server PHP via HTTP POST.
//
// PENTING: http.POST() itu blocking dan bisa memakan waktu beberapa
// detik kalau WiFi/server lambat. Supaya loop() (baca sensor +
// kontrol servo) TIDAK ikut delay, proses kirim HTTP dijalankan
// di task FreeRTOS terpisah (core lain). kirimDataParkir() sendiri
// cuma "menitipkan" angka slot ke queue, langsung selesai (instan).

// Task ini berjalan terus di background, menunggu ada data baru di queue
void taskKirimData(void *parameter)
{
    int slot;

    for (;;)
    {
        // Tunggu sampai ada data masuk ke queue (tidak makan CPU saat idle)
        if (xQueueReceive(queueSlot, &slot, portMAX_DELAY) == pdTRUE)
        {
            if (!wifiModeSTA || WiFi.status() != WL_CONNECTED)
            {
                Serial.println("WiFi belum terhubung, data tidak dikirim.");
                continue;
            }

            HTTPClient http;
            http.setTimeout(4000); // batasi max tunggu 4 detik biar tidak nyangkut lama

            // Bangun URL lengkap dari HOST + PORT + PATH
            String url = "http://" + String(RASPI_HOST) + ":" + String(RASPI_PORT) + String(RASPI_PATH);
            http.begin(url);
            http.addHeader("Content-Type", "text/plain");

            String pesan = String(slot); // hanya angka, teks biasa
            int httpCode = http.POST(pesan);

            if (httpCode > 0)
            {
                String response = http.getString();
                Serial.print("Data terkirim (" + pesan + ") | Balasan server: ");
                Serial.println(response);
            }
            else
            {
                Serial.print("Gagal kirim data. Kode error: ");
                Serial.println(httpCode);
            }

            http.end();
        }
    }
}

// Dipanggil dari tampilSlot() — HANYA menitipkan angka ke queue, tidak menunggu HTTP sama sekali
void kirimDataParkir()
{
    if (queueSlot == NULL) return;

    int slotTersedia = TOTAL_SLOT - kendaraan;

    // xQueueSend dengan timeout 0 = tidak menunggu, langsung lanjut walau queue penuh
    xQueueSend(queueSlot, &slotTersedia, 0);
}

//====================================================
// FUNGSI OLED
//====================================================

void tampilSlot()
{
    display.clearDisplay();

    display.setTextSize(1);
    display.setTextColor(SSD1306_WHITE);
    display.setCursor(0,0);
    display.print("Slot Tersedia");

    display.setTextSize(2);
    display.setCursor(0,20);
    display.print(TOTAL_SLOT - kendaraan);
    display.print("/");
    display.print(TOTAL_SLOT);

    // ====== TAMBAHAN: tampilkan IP yang sedang terhubung ======
    display.setTextSize(1);
    display.setCursor(0, 50);

    if (wifiModeSTA && WiFi.status() == WL_CONNECTED)
    {
        display.print("IP: ");
        display.print(WiFi.localIP());
    }
    else if (WiFi.getMode() == WIFI_AP)
    {
        display.print("AP: ");
        display.print(WiFi.softAPIP());
    }
    else
    {
        display.print("WiFi: belum konek");
    }

    display.display();

    // ====== TAMBAHAN: kirim data slot ke database setiap kali update ======
    kirimDataParkir();
}

//====================================================
// ====== TAMBAHAN: FUNGSI-FUNGSI WIFI MANAGER ======
//====================================================

// Mengisi placeholder %...% pada dashboardHTML dengan data aktual
String processorDashboard(const String& var)
{
    if (var == "SLOT")   return String(TOTAL_SLOT - kendaraan);
    if (var == "TOTAL")  return String(TOTAL_SLOT);
    if (var == "PERSEN")
    {
        int persen = (int)(((float)(TOTAL_SLOT - kendaraan) / TOTAL_SLOT) * 100.0);
        return String(persen);
    }
    if (var == "SSID")   return wifiSSID;
    if (var == "IP")     return WiFi.localIP().toString();
    if (var == "RSSI")   return String(WiFi.RSSI());
    return String();
}

// Menangani submit form ubah SSID/Password (dipakai di mode AP maupun STA)
void handleSaveWiFi(AsyncWebServerRequest *request)
{
    int params = request->params();
    for (int i = 0; i < params; i++)
    {
        const AsyncWebParameter *p = request->getParam(i);
        if (p->isPost())
        {
            if (p->name() == PARAM_SSID)
            {
                wifiSSID = p->value();
                preferences.putString("ssid", wifiSSID);
                Serial.println("SSID baru disimpan: " + wifiSSID);
            }
            if (p->name() == PARAM_PASS)
            {
                wifiPass = p->value();
                preferences.putString("pass", wifiPass);
                Serial.println("Password baru disimpan.");
            }
        }
    }

    request->send(200, "text/html",
        "<h3 style='font-family:Arial;text-align:center;margin-top:40px;'>"
        "Tersimpan. ESP32 akan restart dan mencoba konek ke WiFi baru...</h3>");

    delay(2000);
    ESP.restart();
}

// Coba konek ke WiFi menggunakan SSID & password yang tersimpan
bool initWiFiSTA()
{
    if (wifiSSID == "")
    {
        Serial.println("SSID belum diset.");
        return false;
    }

    WiFi.mode(WIFI_STA);
    WiFi.begin(wifiSSID.c_str(), wifiPass.c_str());

    Serial.print("Menghubungkan ke WiFi");

    unsigned long startAttempt = millis();
    while (WiFi.status() != WL_CONNECTED)
    {
        if (millis() - startAttempt >= WIFI_TIMEOUT)
        {
            Serial.println();
            Serial.println("Gagal konek WiFi (timeout).");
            return false;
        }
        delay(300);
        Serial.print(".");
    }

    Serial.println();
    Serial.print("Terhubung! IP Address: ");
    Serial.println(WiFi.localIP());
    return true;
}

// Jalankan mode Access Point + web server konfigurasi WiFi
void startWiFiManagerAP()
{
    Serial.println("Mengaktifkan mode Access Point untuk konfigurasi WiFi...");

    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_SSID); // tanpa password, bisa ditambah password jika mau

    IPAddress IP = WiFi.softAPIP();
    Serial.print("AP IP address: ");
    Serial.println(IP);
    Serial.println("Hubungkan HP/Laptop ke WiFi: " + String(AP_SSID));
    Serial.println("Lalu buka browser ke: http://192.168.4.1");

    // Kirim halaman HTML langsung dari PROGMEM (tidak perlu LittleFS)
    server.on("/", HTTP_GET, [](AsyncWebServerRequest *request) {
        request->send_P(200, "text/html", wifiManagerHTML);
    });

    // Terima data form (SSID & Password) via POST
    server.on("/save", HTTP_POST, handleSaveWiFi);

    server.begin();

    // ====== TAMBAHAN: langsung update OLED supaya IP AP langsung kelihatan ======
    tampilSlot();
}

// Setup WiFi Manager: coba konek, kalau gagal buka AP konfigurasi
void setupWiFiManager()
{
    preferences.begin("wifi-config", false);

    wifiSSID = preferences.getString("ssid", "");
    wifiPass = preferences.getString("pass", "");

    Serial.println("SSID tersimpan : " + wifiSSID);

    if (initWiFiSTA())
    {
        wifiModeSTA = true;

        // Halaman dashboard: tampilan slot parkir + form ubah SSID/Password
        server.on("/", HTTP_GET, [](AsyncWebServerRequest *request) {
            request->send_P(200, "text/html", dashboardHTML, processorDashboard);
        });

        // Route untuk ubah WiFi langsung dari dashboard (tanpa perlu masuk mode AP)
        server.on("/save", HTTP_POST, handleSaveWiFi);

        server.begin();

        // ====== TAMBAHAN: langsung update OLED supaya IP baru langsung kelihatan ======
        tampilSlot();
    }
    else
    {
        wifiModeSTA = false;
        startWiFiManagerAP();
    }
}

//====================================================
// SETUP
//====================================================

void setup()
{
    Serial.begin(115200);

    servoMasuk.attach(SERVO_IN);
    servoKeluar.attach(SERVO_OUT);

    servoMasuk.write(TUTUP);
    servoKeluar.write(TUTUP);

    Wire.begin(21,22);

    if(!display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDR))
    {
        Serial.println("OLED tidak terdeteksi, cek wiring/alamat I2C!");
        while(true); // stop kalau OLED gagal init
    }

    display.clearDisplay();
    display.display();

    tampilSlot();

    Serial.println("================================");
    Serial.println(" SMART PARKING SYSTEM");
    Serial.println("================================");

    // ====== TAMBAHAN: Siapkan queue & task untuk kirim data (non-blocking) ======
    queueSlot = xQueueCreate(5, sizeof(int));
    xTaskCreatePinnedToCore(
        taskKirimData,   // fungsi task
        "TaskKirimData", // nama task
        4096,            // ukuran stack
        NULL,            // parameter
        1,               // prioritas
        NULL,            // handle task (tidak dipakai)
        0                // dijalankan di Core 0 (loop() jalan di Core 1)
    );

    // ====== TAMBAHAN: Jalankan WiFi Manager ======
    setupWiFiManager();
}

//====================================================
// LOOP
//====================================================

void loop()
{
    kontrolMasuk();
    kontrolKeluar();

    delay(50);
}
//====================================================
// PALANG MASUK
//====================================================

void kontrolMasuk()
{
    int d1 = in1.ping_cm();
    delay(30);

    int d2 = in2.ping_cm();
    delay(30);

    if(d1 == 0) d1 = MAX_DIST;
    if(d2 == 0) d2 = MAX_DIST;

    bool s1 = (d1 <= THRESHOLD);
    bool s2 = (d2 <= THRESHOLD);

    Serial.print("IN1=");
    Serial.print(d1);
    Serial.print("  IN2=");
    Serial.println(d2);

    //=========================
    // BUKA PALANG
    //=========================

    if(!gateMasuk)
    {
        if(s1 || s2)
        {
            servoMasuk.write(BUKA);
            gateMasuk = true;

            Serial.println("PALANG MASUK TERBUKA");
        }
    }

    //=========================
    // TUTUP PALANG
    //=========================

    else
    {
        if(!s1 && !s2)
        {
            // Sensor sudah tidak mendeteksi objek.
            // Jangan langsung tutup — mulai/lanjutkan hitung mundur dulu.
            if(!tungguTutupMasuk)
            {
                tungguTutupMasuk = true;
                waktuMulaiKosongMasuk = millis();
            }
            else if(millis() - waktuMulaiKosongMasuk >= DELAY_TUTUP)
            {
                servoMasuk.write(TUTUP);
                gateMasuk = false;
                tungguTutupMasuk = false;

                // Tambah kendaraan
                if(kendaraan < TOTAL_SLOT)
                {
                    kendaraan++;
                }

                tampilSlot();

                Serial.print("Mobil Masuk | Jumlah = ");
                Serial.println(kendaraan);
            }
        }
        else
        {
            // Sensor mendeteksi objek lagi (mobil masih lewat) -> reset hitung mundur
            tungguTutupMasuk = false;
        }
    }
}

//====================================================
// PALANG KELUAR
//====================================================

void kontrolKeluar()
{
    int d1 = out1.ping_cm();
    delay(30);

    int d2 = out2.ping_cm();
    delay(30);

    if(d1 == 0) d1 = MAX_DIST;
    if(d2 == 0) d2 = MAX_DIST;

    bool s1 = (d1 <= THRESHOLD);
    bool s2 = (d2 <= THRESHOLD);

    Serial.print("OUT1=");
    Serial.print(d1);
    Serial.print("  OUT2=");
    Serial.println(d2);

    //=========================
    // BUKA PALANG
    //=========================

    if(!gateKeluar)
    {
        if(s1 || s2)
        {
            servoKeluar.write(BUKA);
            gateKeluar = true;

            Serial.println("PALANG KELUAR TERBUKA");
        }
    }

    //=========================
    // TUTUP PALANG
    //=========================

    else
    {
        if(!s1 && !s2)
        {
            // Sensor sudah tidak mendeteksi objek.
            // Jangan langsung tutup — mulai/lanjutkan hitung mundur dulu.
            if(!tungguTutupKeluar)
            {
                tungguTutupKeluar = true;
                waktuMulaiKosongKeluar = millis();
            }
            else if(millis() - waktuMulaiKosongKeluar >= DELAY_TUTUP)
            {
                servoKeluar.write(TUTUP);
                gateKeluar = false;
                tungguTutupKeluar = false;

                // Kurangi kendaraan
                if(kendaraan > 0)
                {
                    kendaraan--;
                }

                tampilSlot();

                Serial.print("Mobil Keluar | Jumlah = ");
                Serial.println(kendaraan);
            }
        }
        else
        {
            // Sensor mendeteksi objek lagi (mobil masih lewat) -> reset hitung mundur
            tungguTutupKeluar = false;
        }
    }
}
