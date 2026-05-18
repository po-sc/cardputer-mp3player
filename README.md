# Cardputer MP3 Player

Кастомный MP3-плеер для **M5Stack Cardputer ADV** с выводом через встроенный 3.5mm джек (ES8311 аудио кодек).

## Возможности

- Воспроизведение MP3 с microSD карты
- Отображение названия трека, времени воспроизведения и общей длины (`01:23 / 03:45`)
- Регулировка громкости
- Список соседних треков на экране
- Автопереход к следующему треку
- Двухъядерная архитектура FreeRTOS (аудио и UI на разных ядрах)

## Управление

| Кнопка | Действие |
|--------|----------|
| `D` | Следующий трек |
| `A` | Предыдущий трек |
| `W` | Громче |
| `S` | Тише |
| `Enter` | Пауза / Play |

## Требования

### Железо
- M5Stack Cardputer ADV (ESP32-S3)
- microSD карта (FAT32, до 32 GB)
- Наушники или колонка в 3.5mm джек

### Файлы на SD карте
- Формат: `.mp3`
- Расположение: **корень SD карты** (не в папках)
- Имена файлов: только латиница

> **Важно:** перед использованием удалить скрытые папки macOS с SD карты:
> ```bash
> rm -rf /Volumes/YOUR_SD/.Spotlight-V100 /Volumes/YOUR_SD/.fseventsd
> ```

## Установка

### 1. Установить arduino-cli

```bash
brew install arduino-cli
```

### 2. Добавить плату M5Stack

```bash
arduino-cli config add board_manager.additional_urls \
  https://m5stack.oss-cn-shenzhen.aliyuncs.com/resource/arduino/package_m5stack_index.json
arduino-cli core update-index
arduino-cli core install m5stack:esp32
```

### 3. Установить библиотеки

```bash
arduino-cli lib install "M5Cardputer" "ESP8266Audio"
```

### 4. Прошить

```bash
git clone https://github.com/poscripty/cardputer-mp3player
cd cardputer-mp3player

arduino-cli compile --fqbn m5stack:esp32:m5stack_cardputer .
arduino-cli upload --fqbn m5stack:esp32:m5stack_cardputer --port /dev/tty.usbmodem101 .
```

> Порт на macOS обычно `/dev/tty.usbmodem101` или `/dev/tty.usbmodem2101`. На Windows — `COMx`.

## Архитектура

```
Core 0: Task_Keys
  └─ Опрос клавиатуры (M5Cardputer.Keyboard)
  └─ Рисование UI (защищено mutex)

Core 1: Task_Audio
  └─ Декодирование MP3 (ESP8266Audio / AudioGeneratorMP3)
  └─ Вывод через ES8311 (M5Cardputer.Speaker.playRaw)
  └─ Обновление таймера каждую секунду
```

### Аудио pipeline

```
SD card → AudioFileSourceSD → AudioFileSourceID3 → AudioGeneratorMP3
       → SpeakerOut (тройной буфер 1536 сэмплов)
       → M5Cardputer.Speaker.playRaw()
       → ES8311 → 3.5mm jack
```

### Определение длины трека

Парсится из заголовка MP3-фрейма без сторонних библиотек:
1. Пропустить ID3v2 тег (если есть)
2. Найти sync word `0xFF 0xEx`
3. Прочитать индекс битрейта из 3-го байта фрейма
4. `duration = (fileSize - id3Size) / (bitrate / 8)`

## Известные ограничения

- Только MP3 (WAV/FLAC не поддерживается)
- Файлы только в корне SD (вложенные папки не сканируются)
- Кириллица в именах файлов может не отображаться корректно

## Зависимости

| Библиотека | Версия | Назначение |
|-----------|--------|-----------|
| M5Cardputer | 1.1.1 | HAL для Cardputer ADV |
| M5Unified | 0.2.15 | Speaker, Display |
| ESP8266Audio | 2.4.1 | MP3 декодер |
| m5stack:esp32 | 3.3.7 | Arduino core для ESP32-S3 |
