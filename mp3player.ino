#include <SPI.h>
#include <FS.h>
#include <SD.h>
#include <M5Cardputer.h>
#include <AudioOutput.h>
#include <AudioFileSourceSD.h>
#include <AudioFileSourceID3.h>
#include <AudioGeneratorMP3.h>

#define SD_SCK  40
#define SD_MISO 39
#define SD_MOSI 14
#define SD_CS   12

// ─── AudioOutput через ES8311 ────────────────────────────────────────────────
class SpeakerOut : public AudioOutput {
public:
    SpeakerOut(m5::Speaker_Class* spk) : _spk(spk) {}
    bool begin() override { return true; }
    bool ConsumeSample(int16_t s[2]) override {
        if (_idx < TRI) {
            _buf[_bi][_idx++] = (int16_t)(((int32_t)s[0] + s[1]) / 2);
            return true;
        }
        flush(); return false;
    }
    void flush() override {
        if (_idx == 0) return;
        uint32_t w = 0;
        while (_spk->isPlaying() && w++ < 1000) vTaskDelay(1 / portTICK_PERIOD_MS);
        _spk->playRaw(_buf[_bi], _idx, hertz, false);
        _bi = (_bi < 2) ? _bi + 1 : 0;
        _idx = 0;
    }
    bool stop() override { flush(); while (_spk->isPlaying()) vTaskDelay(1 / portTICK_PERIOD_MS); return true; }
private:
    m5::Speaker_Class* _spk;
    static const int TRI = 1536;
    int16_t _buf[3][TRI];
    size_t _idx = 0, _bi = 0;
};

// ─── Глобальные переменные ───────────────────────────────────────────────────
#define MAX_FILES 100
String audioFiles[MAX_FILES];
int    fileCount  = 0;
int    cur        = 0;
int    vol        = 12;
volatile bool paused   = false;
volatile bool doNext   = false;
volatile bool volChg   = false;
volatile bool needDraw = false;

unsigned long trackStart  = 0;
unsigned long pausedAt    = 0;
unsigned long pausedTotal = 0;
uint32_t      trackDurSec = 0;  // длина трека в секундах

AudioFileSourceSD*  aFile = nullptr;
AudioFileSourceID3* aId3  = nullptr;
AudioGeneratorMP3*  aMp3  = nullptr;
SpeakerOut*         aOut  = nullptr;

// Mutex чтобы два таска не рисовали одновременно
SemaphoreHandle_t dispMutex;

// ─── Вспомогательные ─────────────────────────────────────────────────────────
unsigned long elapsedSec() {
    if (paused && pausedAt > 0)
        return (pausedAt - trackStart - pausedTotal) / 1000;
    if (trackStart == 0) return 0;
    return (millis() - trackStart - pausedTotal) / 1000;
}

String fmtTime(unsigned long s) {
    char b[6]; snprintf(b, 6, "%02lu:%02lu", s / 60, s % 60);
    return String(b);
}

// ─── Длина MP3 из заголовка ──────────────────────────────────────────────────
uint32_t getMP3Duration(const char* path) {
    File f = SD.open(path);
    if (!f) return 0;
    uint32_t fileSize = f.size();
    uint8_t buf[10];
    uint32_t skip = 0;
    if (f.read(buf, 10) == 10 && buf[0]=='I' && buf[1]=='D' && buf[2]=='3') {
        skip = ((uint32_t)(buf[6]&0x7F)<<21)|((uint32_t)(buf[7]&0x7F)<<14)|
               ((uint32_t)(buf[8]&0x7F)<<7)|(uint32_t)(buf[9]&0x7F);
        skip += 10;
    }
    f.seek(skip);
    static const int brTable[16] = {0,32,40,48,56,64,80,96,112,128,160,192,224,256,320,0};
    for (int i = 0; i < 4096; i++) {
        if (f.read() == 0xFF) {
            uint8_t b2 = f.read();
            if ((b2 & 0xE0) == 0xE0) {
                uint8_t b3 = f.read(); f.read();
                int bitrate = brTable[(b3 >> 4) & 0x0F] * 1000;
                f.close();
                if (bitrate > 0) return (fileSize - skip) / (bitrate / 8);
                break;
            }
        }
    }
    f.close();
    return fileSize / 16000;
}

void listFiles(fs::FS& fs, const char* dir) {
    File root = fs.open(dir);
    if (!root || !root.isDirectory()) return;
    File f = root.openNextFile();
    while (f && fileCount < MAX_FILES) {
        if (!f.isDirectory()) {
            String nm = String(f.name());
            // f.name() может возвращать "/song.mp3" или "song.mp3" — нормализуем
            String path = nm.startsWith("/") ? nm : "/" + nm;
            String lo = path; lo.toLowerCase();
            if (lo.endsWith(".mp3"))
                audioFiles[fileCount++] = path;
        }
        f = root.openNextFile();
    }
}

// ─── Загрузка трека ──────────────────────────────────────────────────────────
void loadTrack() {
    if (aMp3 && aMp3->isRunning()) aMp3->stop();
    if (aId3)  { delete aId3;  aId3  = nullptr; }
    if (aFile) { delete aFile; aFile = nullptr; }
    aFile = new AudioFileSourceSD(audioFiles[cur].c_str());
    aId3  = new AudioFileSourceID3(aFile);
    if (!aMp3) aMp3 = new AudioGeneratorMP3();
    aMp3->begin(aId3, aOut);
    trackDurSec = getMP3Duration(audioFiles[cur].c_str());
    trackStart = millis(); pausedAt = 0; pausedTotal = 0; paused = false;
}

// ─── Рисование (только один таск через mutex) ────────────────────────────────
void drawUI() {
    if (xSemaphoreTake(dispMutex, pdMS_TO_TICKS(50)) != pdTRUE) return;

    auto& d = M5Cardputer.Display;
    d.fillScreen(BLACK);

    // Шапка
    d.fillRect(0, 0, 240, 14, 0x0320);
    d.setTextColor(WHITE); d.setTextSize(1);
    d.setCursor(4, 3); d.print("MP3 PLAYER");
    d.setCursor(185, 3); d.printf("%d/%d", cur+1, fileCount);

    // Имя файла
    d.setTextColor(YELLOW); d.setCursor(4, 20);
    String nm = audioFiles[cur];
    if (nm.startsWith("/")) nm = nm.substring(1);
    if (nm.length() > 4 && (nm.endsWith(".mp3") || nm.endsWith(".MP3")))
        nm = nm.substring(0, nm.length()-4);
    if (nm.length() > 29) nm = nm.substring(0, 29);
    d.print(nm);

    // Статус
    d.setTextColor(paused ? RED : GREEN);
    d.setCursor(4, 34); d.print(paused ? "|| PAUSE" : ">> PLAY ");

    // Время: 01:23 / 03:45
    d.setTextColor(WHITE); d.setCursor(4, 48);
    String timeStr = fmtTime(elapsedSec()) + " / " +
                     (trackDurSec > 0 ? fmtTime(trackDurSec) : "--:--");
    d.print(timeStr);

    // Громкость
    d.setTextColor(WHITE); d.setCursor(4, 74);
    d.printf("VOL %2d", vol);
    d.fillRect(52, 74, 150, 5, 0x2104);
    d.fillRect(52, 74, map(vol, 0, 21, 0, 150), 5, CYAN);

    // Список треков
    int y = 88;
    for (int i = cur-1; i <= cur+1; i++) {
        if (i >= 0 && i < fileCount) {
            String n = audioFiles[i];
            if (n.startsWith("/")) n = n.substring(1);
            if (n.length() > 4 && (n.endsWith(".mp3")||n.endsWith(".MP3")))
                n = n.substring(0, n.length()-4);
            if (n.length() > 27) n = n.substring(0, 27);
            if (i == cur) {
                d.fillRect(0, y-1, 240, 13, 0x1082);
                d.setTextColor(WHITE);
            } else {
                d.setTextColor(0x4208);
            }
            d.setCursor(6, y); d.print(n);
        }
        y += 14;
    }

    // Подсказки
    d.setTextColor(0x2945);
    d.setCursor(0, 128); d.print("  A=Prev  D=Next  W=Vol+  S=Vol-  Ent=Pause");

    xSemaphoreGive(dispMutex);
}

void updateProgress() {
    if (xSemaphoreTake(dispMutex, pdMS_TO_TICKS(20)) != pdTRUE) return;
    auto& d = M5Cardputer.Display;
    // Время
    d.fillRect(4, 48, 200, 9, BLACK);
    d.setTextColor(WHITE); d.setTextSize(1);
    d.setCursor(4, 48);
    String timeStr = fmtTime(elapsedSec()) + " / " +
                     (trackDurSec > 0 ? fmtTime(trackDurSec) : "--:--");
    d.print(timeStr);
    xSemaphoreGive(dispMutex);
}

// ─── Task: Клавиатура + дисплей (Core 0) ─────────────────────────────────────
void Task_Keys(void* pv) {
    while (1) {
        M5Cardputer.update();

        if (needDraw) { needDraw = false; drawUI(); }

        if (M5Cardputer.Keyboard.isChange() && M5Cardputer.Keyboard.isPressed()) {
            auto& kb = M5Cardputer.Keyboard;

            // D = следующий, A = предыдущий, W = громче, S = тише, Enter = пауза
            if (kb.isKeyPressed('d') || kb.isKeyPressed('D')) {
                cur = (cur + 1) % fileCount; doNext = true;
            } else if (kb.isKeyPressed('a') || kb.isKeyPressed('A')) {
                cur = (cur - 1 + fileCount) % fileCount; doNext = true;
            } else if (kb.isKeyPressed('w') || kb.isKeyPressed('W')) {
                vol = min(vol + 1, 21); volChg = true; drawUI();
            } else if (kb.isKeyPressed('s') || kb.isKeyPressed('S')) {
                vol = max(vol - 1, 0);  volChg = true; drawUI();
            } else if (kb.isKeyPressed(KEY_ENTER)) {
                paused = !paused;
                if (paused) { pausedAt = millis(); }
                else { if (pausedAt > 0) pausedTotal += millis()-pausedAt; pausedAt = 0; }
                drawUI();
            }
        }
        vTaskDelay(30 / portTICK_PERIOD_MS);
    }
}

// ─── Task: Аудио (Core 1) ────────────────────────────────────────────────────
void Task_Audio(void* pv) {
    unsigned long lastProgress = 0;
    while (1) {
        if (volChg) {
            aOut->SetGain((float)vol / 21.0f);
            M5Cardputer.Speaker.setVolume(map(vol, 0, 21, 0, 255));
            volChg = false;
        }
        if (doNext) {
            loadTrack(); doNext = false; needDraw = true;
        }
        if (!paused && aMp3) {
            if (!aMp3->loop()) {
                cur = (cur + 1) % fileCount;
                loadTrack(); needDraw = true;
            }
        }
        if (!paused && millis() - lastProgress > 1000) {
            lastProgress = millis();
            updateProgress();
        }
        vTaskDelay(10 / portTICK_PERIOD_MS);
    }
}

// ─── Setup ───────────────────────────────────────────────────────────────────
void setup() {
    auto cfg = M5.config();
    M5Cardputer.begin(cfg, true);
    M5Cardputer.Display.setRotation(1);
    M5Cardputer.Display.setBrightness(180);

    dispMutex = xSemaphoreCreateMutex();

    // SD — сначала, до спикера (как в рабочем VolosR)
    M5Cardputer.Display.fillScreen(BLACK);
    M5Cardputer.Display.setTextColor(WHITE);
    M5Cardputer.Display.setCursor(4, 20);

    SPI.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);
    if (!SD.begin(SD_CS, SPI, 25000000)) {
        M5Cardputer.Display.setTextColor(RED);
        M5Cardputer.Display.print("SD ERROR!");
        while (1) delay(1000);
    }

    // Спикер — после SD
    M5Cardputer.Speaker.setVolume(map(vol, 0, 21, 0, 255));
    M5Cardputer.Speaker.tone(880, 150);
    delay(200);

    aOut = new SpeakerOut(&M5Cardputer.Speaker);
    aOut->SetRate(44100); aOut->SetChannels(2);
    aOut->SetGain((float)vol / 21.0f); aOut->begin();

    listFiles(SD, "/");

    // Показать что нашли (диагностика)
    M5Cardputer.Display.setTextColor(WHITE);
    M5Cardputer.Display.setCursor(4, 40);
    M5Cardputer.Display.printf("Found: %d files", fileCount);
    if (fileCount > 0) {
        M5Cardputer.Display.setCursor(4, 56);
        M5Cardputer.Display.print(audioFiles[0]);
    }
    delay(2000);

    if (fileCount == 0) {
        // Показать всё что есть на карте
        M5Cardputer.Display.fillScreen(BLACK);
        M5Cardputer.Display.setTextColor(YELLOW);
        M5Cardputer.Display.setCursor(4, 4);
        M5Cardputer.Display.print("No MP3 found. Files on SD:");
        int y = 20;
        File root = SD.open("/");
        File f = root.openNextFile();
        while (f && y < 130) {
            M5Cardputer.Display.setCursor(4, y);
            M5Cardputer.Display.print(f.name());
            y += 12; f = root.openNextFile();
        }
        while (1) delay(1000);
    }

    loadTrack();
    drawUI();

    xTaskCreatePinnedToCore(Task_Keys,  "keys",  8192,  NULL, 2, NULL, 0);
    xTaskCreatePinnedToCore(Task_Audio, "audio", 10240, NULL, 3, NULL, 1);
}

void loop() {}
