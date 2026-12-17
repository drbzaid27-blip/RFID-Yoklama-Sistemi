# Katkıda Bulunma Rehberi

Bu açık kaynak projeye katkıda bulunmayı düşündüğünüz için teşekkürler!

## Nasıl Katkıda Bulunabilirsiniz?

1. **Hata Bildirimi (Issue):** Bir sorunla karşılaşırsanız, kullandığınız ESP32-CAM kartı, Arduino-ESP32 sürümü, kütüphane sürümleri ve sorunu yeniden üretme adımlarını belirterek yeni bir *Issue* açın.
2. **Özellik Önerisi:** Yeni bir özellik önermeden önce mevcut *Issue* kayıtlarını kontrol edin; benzer bir öneri yoksa yeni bir tane açarak tartışın.
3. **Pull Request (PR):**
   - Depoyu fork'layın ve yeni bir dal (branch) oluşturun.
   - Değişikliklerinizi mümkün olduğunca küçük ve odaklı tutun.
   - Kod içindeki yorum satırlarını **Türkçe** yazmaya özen gösterin.
   - `firmware/RFID_Yoklama_2/RFID_Yoklama_2.ino` içinde üretim ayarını (`ENABLE_TEST_MODE 0`) bozmayın.
   - Arayüz (`WebAssets.h`) değişikliklerinde Arduino `.ino` ön işlemcisinden etkilenmemek için HTML/CSS/JS kodunu bu başlık dosyasında tutun.
   - Değişikliğinizi gerçek donanım üzerinde test ettiyseniz PR açıklamasında kısaca belirtin.

## Kod ve Dokümantasyon Dili

- Tüm dokümantasyon, arayüz metinleri ve kod içi açıklama satırları **Türkçe** olmalıdır.
- Gerçek şifreler, kişisel öğrenci verileri veya `/db.json` yedekleri depoya eklenmemelidir.
