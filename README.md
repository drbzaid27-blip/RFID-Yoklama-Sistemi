# RFID Yoklama Sistemi

ESP32-CAM tabanlı, internet bağlantısı gerektirmeyen yerel öğrenci yoklama ve geçiş kontrol sistemidir. Öğrenciler derse giriş ve çıkışlarını MFRC522 RFID kartlarıyla yapar; öğretmen ise yerel Wi-Fi ağı üzerinden çalışan web arayüzü ile sınıf, ders, devamsızlık, misafir giriş onayı ve PDF rapor işlemlerini yönetir.

## Özellikler

- **Yerel Wi-Fi ve Giriş Portalı (Captive Portal):** ESP32-CAM kendi ağını (`Yoklama Sistemi`, varsayılan IP: `192.168.4.1`) oluşturur; harici sunucu veya internet bağlantısı gerekmez.
- **Sınıf ve Ders Yönetimi:** Sınıf ve ders eklenebilir. Öğrenci listesi ve devamsızlık kayıtları her ders için ayrı tutulur.
- **Dinamik Öğrenci Kapasitesi:** Kayıtlar cihazın **LittleFS** flash belleğinde akışlı (streamed) dosyalar halinde saklanır ve arayüzde sayfalanır.
- **Giriş/Çıkış ve Bariyer Kontrolü:** Öğretmen kartı geçiş bariyeri için kullanılan SG90 servo motoru (`90°` kapalı, `180°` giriş, `0°` çıkış) ve yönetici onaylarını kontrol eder.
- **Devamsızlık ve Giriş Onayı:** Ders bittiğinde sınıfta olmayan öğrenciye 1 gün devamsızlık işlenir. Temel devamsızlık sınırı `5` gündür (maksimum ek süre `30` gün). Sınıra ulaşan veya başka sınıf/derse kayıtlı öğrenciler için öğretmene giriş onayı isteği düşer.
- **Saat Doğrulama (DS1302 RTC):** Tarih ve saat bilgisi DS1302 modülünden düzenli olarak doğrulanır. Gerekirse telefon saati geçici olarak eşitlenebilir.
- **PDF Rapor:** Ders sonunda katılım ve devamsızlık raporu web arayüzünden PDF olarak indirilebilir.
- **Taşınabilir Windows Başlatıcı:** `tools/Yoklama_Sistemi_Ac.cmd` dosyası ile Windows bilgisayarlarda tek tıkla cihazın Wi-Fi ağına bağlanıp yönetim paneli açılabilir.
- **Ağ Güvenliği ve Ayarlar:** Wi-Fi adı (SSID) ve şifresi profilden öğretmen kartı onayıyla değiştirilebilir; yönetici hesabı silindiğinde şifresiz `Yoklama Sistemi` varsayılan ağına dönülür.

## Donanım ve Bağlantılar

Tabloda yalnızca veri ve kontrol sinyalleri listelenmiştir (besleme ve toprak bağlantıları hariçtir):

| Modül | Sinyal Pini | ESP32-CAM Pini / Bağlantı | İşlev |
| :--- | :--- | :--- | :--- |
| **RC522 (MFRC522)** | SDA / SS | `GPIO15` | SPI cihaz seçimi |
| **RC522 (MFRC522)** | SCK | `GPIO14` | SPI saat sinyali |
| **RC522 (MFRC522)** | MISO | `GPIO12` | Okuyucudan ESP32-CAM'e veri |
| **RC522 (MFRC522)** | MOSI | `GPIO13` | ESP32-CAM'den okuyucuya veri |
| **RC522 (MFRC522)** | RST | Doğrudan `3.3 V` | Reset girişini etkin tutar (SPI yazılımsal sıfırlama kullanılır) |
| **DS1302 RTC** | DAT / IO | `GPIO3` | Saat verisi (`UART0` kapalı tutulur) |
| **DS1302 RTC** | CLK / SCLK | `GPIO0` | Saat darbe sinyali |
| **DS1302 RTC** | CE / RST | `GPIO2` | Saat modülünü etkinleştirme (güvenli önyükleme için GND'ye `10kΩ` pull-down önerilir) |
| **SG90 Servo** | Sarı sinyal kablosu | `GPIO16` | Servo bariyer konum kontrol sinyali |
| **Aktif Buzzer** | SIG / S | `GPIO4` | Sesli uyarı kontrolü (kart üzerindeki flaş LED'i ile ortaktır) |

## Klasör Yapısı

```text
RFID-Yoklama-Sistemi/
├── firmware/
│   └── RFID_Yoklama_2/
│       ├── RFID_Yoklama_2.ino   # Ana ESP32-CAM Arduino yazılımı
│       └── WebAssets.h          # PROGMEM içinde gömülü Türkçe web arayüzü
├── tools/
│   └── Yoklama_Sistemi_Ac.cmd   # Windows için taşınabilir Wi-Fi ve arayüz başlatıcısı
├── docs/
│   └── RFID_Yoklama_Sistemi_Tam_Kullanim_Kilavuzu.pdf  # 16 sayfalık detaylı kullanım kılavuzu
├── CONTRIBUTING.md
├── LICENSE
└── README.md
```

## Kurulum ve Yükleme (Arduino IDE)

1. **Arduino IDE** içinde **ESP32 (Arduino-ESP32 3.x)** kart paketini kurun ve kart olarak `AI Thinker ESP32-CAM` (veya kullandığınız ESP32-CAM kartı) seçin.
2. Kütüphane Yöneticisi üzerinden aşağıdaki kütüphaneleri yükleyin:
   - `MFRC522`
   - `Rtc by Makuna` (`ThreeWire.h`, `RtcDS1302.h`)
   - `ESP32Servo`
   - `ArduinoJson`
   *(Diğer kütüphaneler — `WiFi`, `WebServer`, `DNSServer`, `LittleFS`, `SPI`, `mbedtls/sha256` — ESP32 çekirdeği ile birlikte gelir.)*
3. `firmware/RFID_Yoklama_2/RFID_Yoklama_2.ino` dosyasını açın. `WebAssets.h` dosyası aynı klasörde bulunmalıdır.
4. Gerçek kullanımda `ENABLE_TEST_MODE` değerinin `0` olduğundan emin olun:
   ```cpp
   #define ENABLE_TEST_MODE 0
   ```
5. Kodu ESP32-CAM'e yükleyin.

> **Not:** Veri kurtarma gerekiyorsa `LittleFS` bölümünü yeniden biçimlendirmeden veya yeniden yüklemeden önce `/db.json` dosyasını yedekleyin.

## İlk Kullanım

1. Cihaza **5 V** güç verin ve birkaç saniye bekleyin.
2. Telefon veya bilgisayardan **`Yoklama Sistemi`** Wi-Fi ağına bağlanın. *"İnternet yok"* uyarısında bağlantıyı koruyun.
3. Tarayıcıdan **`http://192.168.4.1/`** adresini açın (Windows için `tools/Yoklama_Sistemi_Ac.cmd` dosyasını da kullanabilirsiniz).
4. Sırasıyla öğretmen hesabı oluşturun, saati kontrol edin, sınıf ve ders ekleyin, ardından öğrencileri RFID kartlarıyla kaydedin.

Adım adım görsel ve detaylı anlatım için [docs/RFID_Yoklama_Sistemi_Tam_Kullanim_Kilavuzu.pdf](docs/RFID_Yoklama_Sistemi_Tam_Kullanim_Kilavuzu.pdf) dosyasına bakabilirsiniz.

## Katkıda Bulunma

Hata bildirimleri, iyileştirme önerileri ve pull request'ler için [CONTRIBUTING.md](CONTRIBUTING.md) dosyasını inceleyebilirsiniz.

## Lisans

Bu proje [MIT Lisansı](LICENSE) altında açık kaynak olarak sunulmaktadır.
