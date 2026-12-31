/* MyOBS Encoder: interface texts in English (in the code), Russian and Kazakh (this table).
 *
 * T("English text") gives the text in the chosen language. The language: the Encoder's own choice
 * (its list on top), else the language of MyOBS (Settings → Interface), else the system's.
 * Texts of the engine part (errors, notes) come in English and are translated here too; a text with a
 * detail after it («codec: detail») is translated by its known beginning. A text missing from the table
 * stays English and is listed by Missing() (the CI demo fails on it). */
#pragma once

#include <QHash>
#include <QLocale>
#include <QSet>
#include <QSettings>
#include <QString>

namespace texts {

inline QString &Current()
{
	static QString code = "en";
	return code;
}

inline QString Language()
{
	return Current();
}

inline void SetLanguage(const QString &code)
{
	Current() = code == "ru" || code == "kk" ? code : "en";
}

/* the start: own choice, MyOBS's, the system's */
inline QString StartLanguage()
{
	QString code = QSettings().value("ui/language").toString();
	if (code.isEmpty())
		code = QSettings("MyOBS", "MyOBS").value("ui/language").toString();
	if (code.isEmpty()) {
		const QString sys = QLocale::system().name();
		code = sys.startsWith("ru") ? "ru" : sys.startsWith("kk") ? "kk" : "en";
	}
	return code == "ru" || code == "kk" ? code : "en";
}

struct Entry {
	const char *en, *ru, *kk;
};

inline const QHash<QString, std::pair<QString, QString>> &Table()
{
	static const Entry entries[] = {
		/* window */
		{"Prepares clips for the show: the working codec of MyOBS (H.264, a key frame every 10 frames, no B-frames, 40 Mbit/s, MKV) - instant seeking in the «Clip» input. Only before the show: during a show the Encoder only warns.",
		 "Готовит клипы к эфиру: рабочий кодек MyOBS (H.264, ключевой кадр каждые 10 кадров, без B-кадров, 40 Мбит/с, MKV) — мгновенная перемотка во входе «Клип». Только до эфира: во время эфира Encoder лишь предупреждает.",
		 "Клиптерді эфирге дайындайды: MyOBS жұмыс кодегі (H.264, әр 10 кадр сайын кілттік кадр, B-кадрсыз, 40 Мбит/с, MKV) — «Клип» кірісінде лезде айналдыру. Тек эфирге дейін: эфир кезінде Encoder тек ескертеді."},
		{"Language", "Язык", "Тіл"},
		{"Preset", "Пресет", "Пресет"},
		{"Encodes on", "Кодирует", "Кодтайды"},
		{"Size", "Размер", "Өлшемі"},
		{"Frame rate", "Кадровая частота", "Кадр жиілігі"},
		{"Deinterlace", "Деинтерлейс", "Деинтерлейс"},
		{"Loudness", "Громкость", "Дауыс қаттылығы"},
		{"Sound", "Звук", "Дыбыс"},
		{"Encoder", "Кодер", "Кодер"},
		{"card", "видеокарта", "бейнекарта"},
		{"Save to", "Куда сохранять", "Қайда сақтау"},
		{"If the file exists", "Если файл уже есть", "Файл бар болса"},
		{"File name", "Имя файла", "Файл аты"},
		{"Queue", "Очередь", "Кезек"},
		{"Preview and in / out", "Просмотр и in / out", "Қарау және in / out"},
		{"Log and errors", "Лог и ошибки", "Журнал және қателер"},
		{"Drag video files or folders here, or «+ Add files…». Click a file - its picture and in / out on the right. Drag a row to put it earlier or later in the queue.",
		 "Перетащите сюда видеофайлы или папки, или «+ Добавить файлы…». Щелчок по файлу — его картинка и in / out справа. Перетаскивайте строку, чтобы поставить файл раньше или позже в очереди.",
		 "Бейнефайлдарды не қалталарды осында сүйреңіз немесе «+ Файл қосу…». Файлды шертсеңіз — суреті мен in / out оң жақта. Жолды сүйреп, файлды кезекте ертерек не кейінірек қоюға болады."},
		{"+ Add files…", "+ Добавить файлы…", "+ Файл қосу…"},
		{"Remove", "Убрать", "Алып тастау"},
		{"Start", "Старт", "Бастау"},
		{"Stop", "Стоп", "Тоқтату"},
		{"Cancel file", "Отменить файл", "Файлды болдырмау"},
		{"Folder…", "Папка…", "Қалта…"},
		{"Encode the waiting files one after another", "Закодировать ожидающие файлы один за другим", "Күтіп тұрған файлдарды бірінен соң бірін кодтау"},
		{"Stop now: the running file goes back to waiting, its unfinished file is deleted",
		 "Остановить сейчас: текущий файл возвращается в ожидание, недописанный файл удаляется",
		 "Қазір тоқтату: ағымдағы файл күтуге қайтады, аяқталмаған файл өшіріледі"},
		{"Take the chosen files out of the work (a running one stops, the queue goes on)",
		 "Снять выбранные файлы с работы (текущий останавливается, очередь идёт дальше)",
		 "Таңдалған файлдарды жұмыстан алу (ағымдағысы тоқтайды, кезек жалғасады)"},
		{"Folder for the encoded files", "Папка для готовых файлов", "Дайын файлдар қалтасы"},
		{"Own settings", "Свои настройки", "Өз баптаулары"},
		{"As the source", "Как у исходника", "Бастапқыдағыдай"},
		{"Automatic", "Автоматически", "Автоматты"},
		{"Automatic (interlaced files)", "Автоматически (чересстрочные файлы)", "Автоматты (жоларалық файлдар)"},
		{"Always", "Всегда", "Әрқашан"},
		{"Never", "Никогда", "Ешқашан"},
		{"As it is", "Не менять", "Өзгертпеу"},
		{"-23 LUFS (EBU R128, TV)", "−23 LUFS (EBU R128, ТВ)", "−23 LUFS (EBU R128, ТД)"},
		{"-16 LUFS (internet)", "−16 LUFS (интернет)", "−16 LUFS (интернет)"},
		{"AAC 320 kbit/s — .mp4 file", "AAC 320 кбит/с — файл .mp4", "AAC 320 кбит/с — .mp4 файлы"},
		{"PCM 16 bit 48 kHz — .mov file", "PCM 16 бит 48 кГц — файл .mov", "PCM 16 бит 48 кГц — .mov файлы"},
		{"PCM 24 bit 48 kHz — .mov file", "PCM 24 бит 48 кГц — файл .mov", "PCM 24 бит 48 кГц — .mov файлы"},
		{"x264 (processor)", "x264 (процессор)", "x264 (процессор)"},
		{"Next to the source", "Рядом с исходником", "Бастапқы файлдың жанында"},
		{"Own folder", "Своя папка", "Өз қалтасы"},
		{"Overwrite", "Перезаписать", "Қайта жазу"},
		{"Skip", "Пропустить", "Өткізіп жіберу"},
		{"Interlaced video (25i, 29.97i) is made progressive (bwdif). Automatic: only files that are interlaced.",
		 "Чересстрочное видео (25i, 29.97i) становится прогрессивным (bwdif). Автоматически: только чересстрочные файлы.",
		 "Жоларалық бейне (25i, 29.97i) прогрессивті болады (bwdif). Автоматты: тек жоларалық файлдар."},
		{"One gain for the whole file, measured by EBU R128 (integrated loudness); never louder than -1 dBFS peak.",
		 "Одно усиление на весь файл по замеру EBU R128 (интегральная громкость); пик никогда не выше −1 dBFS.",
		 "Бүкіл файлға бір күшейту, EBU R128 бойынша өлшенеді (интегралдық қаттылық); шың ешқашан −1 dBFS-тен жоғары емес."},
		{"The sound also chooses the file: AAC goes into MP4, PCM into MOV (MP4 does not carry PCM for Resolve or Premiere). PCM: every sample exact after a seek - the clip jumps without a click; AAC: a smaller file.",
		 "Звук выбирает и файл: AAC пишется в MP4, PCM — в MOV (MP4 не несёт PCM для Resolve и Premiere). PCM: после перемотки каждый отсчёт точен — клип прыгает без щелчка; AAC: файл меньше.",
		 "Дыбыс файлды да таңдайды: AAC MP4-ке, PCM MOV-қа жазылады (MP4 Resolve мен Premiere үшін PCM-ді көтермейді). PCM: айналдырудан кейін әр үлгі дәл — клип шертпесіз секіреді; AAC: файл кішірек."},
		{"NVENC, AMF, Quick Sync encode on the graphics card; x264 on the processor (slower). Automatic: the card's own, else the next one.",
		 "NVENC, AMF, Quick Sync кодируют на видеокарте; x264 — на процессоре (медленнее). Автоматически: кодер выбранной карты, иначе следующий.",
		 "NVENC, AMF, Quick Sync бейнекартада кодтайды; x264 — процессорда (баяуырақ). Автоматты: таңдалған картаның кодері, болмаса келесісі."},
		{"The graphics card by its name (as in MyOBS). NVENC: the card's number among the NVIDIA cards.",
		 "Видеокарта по имени (как в MyOBS). NVENC: номер карты среди карт NVIDIA.",
		 "Бейнекарта аты бойынша (MyOBS-тағыдай). NVENC: NVIDIA карталары арасындағы нөмірі."},
		{"Skip: a file whose result is already there is not encoded again", "Пропустить: файл, результат которого уже есть, не кодируется снова",
		 "Өткізіп жіберу: нәтижесі бар файл қайта кодталмайды"},
		{"File", "Файл", "Файл"},
		{"Length", "Длительность", "Ұзақтығы"},
		{"Source", "Исходник", "Бастапқы"},
		{"In / out", "In / out", "In / out"},
		{"Status", "Статус", "Күйі"},
		{"Progress", "Прогресс", "Барысы"},
		{"Working codec 1080p50", "Рабочий кодек 1080p50", "Жұмыс кодегі 1080p50"},
		{"Working codec 1080 (rate as the source)", "Рабочий кодек 1080 (частота как у исходника)", "Жұмыс кодегі 1080 (жиілік бастапқыдағыдай)"},
		{"4K 2160 (rate as the source)", "4K 2160 (частота как у исходника)", "4K 2160 (жиілік бастапқыдағыдай)"},
		{"Deinterlace (automatic for interlaced files)", "Деинтерлейс (автоматически для чересстрочных файлов)", "Деинтерлейс (жоларалық файлдар үшін автоматты)"},
		{"Quality", "Качество", "Сапа"},
		{"Own bit rate", "Свой битрейт", "Өз биттік жылдамдығы"},
		{"The video's bit rate for H.264 (constant, CBR), exactly as given whatever the size", "Битрейт видео для H.264 (постоянный, CBR) — ровно как задан, при любом размере", "H.264 үшін бейненің биттік жылдамдығы (тұрақты, CBR) — кез келген өлшемде дәл берілгендей"},
		{"Codec", "Кодек", "Кодек"},
		{"Automatic: working H.264, files with alpha - ProRes 4444", "Авто: рабочий H.264, файлы с альфой — ProRes 4444", "Авто: жұмыс H.264, альфасы бар файлдар — ProRes 4444"},
		{"Working codec H.264", "Рабочий кодек H.264", "Жұмыс кодегі H.264"},
		{"ProRes", "ProRes", "ProRes"},
		{"H.264: the MyOBS working codec (key frame every 10 frames, small files). ProRes: every frame a key frame, bigger files, for editing and graphics; 4444 and 4444 XQ can keep an alpha channel.", "H.264 — рабочий кодек MyOBS (ключевой кадр каждые 10 кадров, файлы небольшие). ProRes — каждый кадр ключевой, файлы больше, для монтажа и графики; 4444 и 4444 XQ умеют хранить альфа-канал.", "H.264 — MyOBS жұмыс кодегі (әр 10 кадр сайын негізгі кадр, файлдар шағын). ProRes — әр кадр негізгі, файлдар үлкенірек, монтаж бен графика үшін; 4444 және 4444 XQ альфа-арнаны сақтай алады."},
		{"Profile:", "Профиль:", "Профиль:"},
		{"Alpha channel", "Альфа-канал", "Альфа-арна"},
		{"Keep the source's transparency: ProRes 4444 / 4444 XQ (and Automatic) carry it; H.264 and ProRes 422 cannot. Off: the picture without transparency.", "Сохранить прозрачность исходника: её несут ProRes 4444 / 4444 XQ (и «Авто»); H.264 и ProRes 422 не умеют. Выключено — картинка без прозрачности.", "Бастапқының мөлдірлігін сақтау: оны ProRes 4444 / 4444 XQ (және «Авто») сақтайды; H.264 және ProRes 422 сақтай алмайды. Өшірулі — мөлдірліксіз сурет."},
		{"ProRes %1: its rate follows the picture; the quality level makes it finer or lighter, «Own bit rate» = the profile's own rate.", "ProRes %1: битрейт зависит от картинки; уровень качества делает его точнее или легче, «Свой битрейт» — собственный битрейт профиля.", "ProRes %1: биттік жылдамдық суретке байланысты; сапа деңгейі оны дәлірек не жеңілірек етеді, «Өз биттік жылдамдығы» — профильдің өз жылдамдығы."},
		{"H.264 for %1×%2: %3 Mbit/s", "H.264 для %1×%2: %3 Мбит/с", "%1×%2 үшін H.264: %3 Мбит/с"},
		{"Alpha off: files with alpha go to H.264 without transparency.", "Альфа выключена: файлы с альфой кодируются в H.264 без прозрачности.", "Альфа өшірулі: альфасы бар файлдар мөлдірліксіз H.264-ке кодталады."},
		{"the source's alpha is not kept", "альфа-канал исходника не сохранён", "бастапқының альфа-арнасы сақталмады"},
		{"ProRes is not available here", "ProRes здесь недоступен", "ProRes мұнда қолжетімсіз"},
		{"the source has alpha: ProRes keeps it", "у исходника есть альфа-канал: ProRes его сохранил", "бастапқыда альфа-арна бар: ProRes оны сақтады"},
		{"Economy", "Экономное", "Үнемді"},
		{"Working", "Рабочее", "Жұмыс"},
		{"High", "Высокое", "Жоғары"},
		{"Maximum", "Максимальное", "Ең жоғары"},
		{"Mbit/s", "Мбит/с", "Мбит/с"},
		{"The bit rate of the video (constant, CBR) for a 1080 picture; a bigger picture gets more (4K about 3 times). High and Maximum also use the encoder's slower, finer settings. Working = what MyOBS records itself.", "Битрейт видео (постоянный, CBR) для картинки 1080; большей картинке — больше (4K примерно в 3 раза). «Высокое» и «Максимальное» ещё и включают более медленные, точные настройки кодера. «Рабочее» — как MyOBS пишет сам.", "Бейненің биттік жылдамдығы (тұрақты, CBR) 1080 сурет үшін; үлкен суретке — көбірек (4K шамамен 3 есе). «Жоғары» мен «Ең жоғары» кодердің баяу, дәл баптауларын да қосады. «Жұмыс» — MyOBS өзі жазатындай."},
		{"For %1×%2: %3 Mbit/s", "Для %1×%2: %3 Мбит/с", "%1×%2 үшін: %3 Мбит/с"},
		{"the size as the source: by its size", "размер как у исходника — по его размеру", "өлшемі бастапқыдағыдай — соның өлшемімен"},
		{"As the MyOBS project", "Как у проекта MyOBS", "MyOBS жобасындағыдай"},
		{"4K 2160p50", "4K 2160p50", "4K 2160p50"},
		{"As the source (size and rate)", "Как у исходника (размер и частота)", "Бастапқыдағыдай (өлшем мен жиілік)"},
		{"MyOBS is not running: its last format", "MyOBS не запущен: его последний формат", "MyOBS іске қосылмаған: соңғы форматы"},
		{"{name} - the source's name, {preset}, {in}, {out} - the range. The extension follows the sound: .mp4 with AAC, .mov with PCM. Example:",
		 "{name} — имя исходника, {preset}, {in}, {out} — отрезок. Расширение по звуку: .mp4 с AAC, .mov с PCM. Пример:",
		 "{name} — бастапқы файлдың аты, {preset}, {in}, {out} — кесінді. Кеңейтім дыбысқа сай: AAC-пен .mp4, PCM-мен .mov. Мысал:"},
		{"checking…", "проверка…", "тексерілуде…"},
		{"no H.264 encoder opens on this computer", "на этом компьютере не открывается ни один кодер H.264", "бұл компьютерде бірде-бір H.264 кодері ашылмайды"},
		{"on the processor (no graphics card encoder here)", "на процессоре (кодера видеокарты здесь нет)", "процессорда (мұнда бейнекарта кодері жоқ)"},
		{"streaming", "стрим", "стрим"},
		{"recording", "запись", "жазба"},
		{"screens", "экраны", "экрандар"},
		{"NDI / SRT outputs", "выходы NDI / SRT", "NDI / SRT шығыстары"},
		{"MyOBS is on air now: %1. Encoding takes processor and graphics card time and can disturb the show - prepare clips before the show. The queue starts only after a confirmation and runs at low priority.",
		 "В MyOBS сейчас эфир: %1. Кодирование занимает процессор и видеокарту и может помешать эфиру — готовьте клипы до эфира. Очередь запускается только после подтверждения и идёт с низким приоритетом.",
		 "MyOBS-та қазір эфир: %1. Кодтау процессор мен бейнекартаны алады және эфирге кедергі келтіруі мүмкін — клиптерді эфирге дейін дайындаңыз. Кезек тек растаудан кейін басталады және төмен басымдықпен жүреді."},
		{"MyOBS is on air now (%1).\n\nEncoding takes processor and graphics card time and can disturb the show. Prepare the clips before the show.\n\nStart anyway, at low priority?",
		 "В MyOBS сейчас эфир (%1).\n\nКодирование занимает процессор и видеокарту и может помешать эфиру. Готовьте клипы до эфира.\n\nВсё равно начать, с низким приоритетом?",
		 "MyOBS-та қазір эфир (%1).\n\nКодтау процессор мен бейнекартаны алады және эфирге кедергі келтіруі мүмкін. Клиптерді эфирге дейін дайындаңыз.\n\nСонда да төмен басымдықпен бастау керек пе?"},
		{"MyOBS went on air: the encoding continues at low priority.", "В MyOBS начался эфир: кодирование продолжается с низким приоритетом.",
		 "MyOBS-та эфир басталды: кодтау төмен басымдықпен жалғасады."},
		{"Low priority: MyOBS keeps the processor and the graphics card first.", "Низкий приоритет: процессор и видеокарта в первую очередь для MyOBS.",
		 "Төмен басымдық: процессор мен бейнекарта алдымен MyOBS үшін."},
		{"Normal priority.", "Обычный приоритет.", "Қалыпты басымдық."},
		{"Started.", "Старт.", "Басталды."},
		{"Stopped: the running file goes back to waiting.", "Стоп: текущий файл возвращается в ожидание.", "Тоқтатылды: ағымдағы файл күтуге қайтады."},
		{"Cancelled", "Отменено", "Болдырылмады"},
		{"The range of a file that is being encoded does not change.", "Отрезок файла, который сейчас кодируется, не меняется.",
		 "Қазір кодталып жатқан файлдың кесіндісі өзгермейді."},
		{"Ready. FFmpeg libraries:", "Готово к работе. Библиотеки FFmpeg:", "Жұмысқа дайын. FFmpeg кітапханалары:"},
		{"Not a file", "Не файл", "Файл емес"},
		{"Cannot read", "Не читается", "Оқылмайды"},
		{"already in the working codec (it can still be encoded, e.g. to cut it)", "уже в рабочем кодеке (закодировать всё равно можно, например чтобы подрезать)",
		 "жұмыс кодегінде тұр (бәрібір кодтауға болады, мысалы кесу үшін)"},
		{"From MyOBS", "Из MyOBS", "MyOBS-тан"},
		{"A file is being encoded. Stop and close?", "Идёт кодирование файла. Остановить и закрыть?", "Файл кодталып жатыр. Тоқтатып, жабу керек пе?"},
		{"Waiting", "Ожидает", "Күтуде"},
		{"Encoding", "Кодируется", "Кодталуда"},
		{"Done", "Готово", "Дайын"},
		{"Error", "Ошибка", "Қате"},
		{"Skipped: the file exists", "Пропущен: файл уже есть", "Өткізілді: файл бар"},
		{"whole file", "весь файл", "бүкіл файл"},
		{"to the end", "до конца", "соңына дейін"},
		{"of", "из", "/"},
		{"for MyOBS clip", "для клипа MyOBS", "MyOBS клипі үшін"},
		{"Already in the working codec", "Уже в рабочем кодеке", "Жұмыс кодегінде тұр"},
		{"Time left", "Осталось", "Қалды"},
		{"files in the queue", "файлов в очереди", "файл кезекте"},
		{"Higher in the queue", "Выше в очереди", "Кезекте жоғарырақ"},
		{"Lower in the queue", "Ниже в очереди", "Кезекте төменірек"},
		{"The queue order changed: the first file still waiting is the one that runs next.",
		 "Порядок очереди изменён: следующим пойдёт первый файл, который ещё ждёт.",
		 "Кезек тәртібі өзгерді: келесі болып әлі күтіп тұрған бірінші файл кетеді."},
		{"Encode again", "Закодировать снова", "Қайта кодтау"},
		{"Show the result in its folder", "Показать готовый файл в папке", "Дайын файлды қалтада көрсету"},
		{"done", "готово", "дайын"},
		{"frames", "кадров", "кадр"},
		{"deinterlaced", "деинтерлейс", "деинтерлейс"},
		{"gain", "усиление", "күшейту"},
		{"MyOBS gets the new file for clip", "MyOBS получает новый файл для клипа", "MyOBS клип үшін жаңа файл алады"},
		{"error", "ошибка", "қате"},
		{"cancelled, nothing written", "отменён, ничего не записано", "болдырылмады, ештеңе жазылмады"},
		{"skipped, the file exists", "пропущен, файл уже есть", "өткізілді, файл бар"},
		{"Add video files", "Добавить видеофайлы", "Бейнефайлдар қосу"},
		{"Video", "Видео", "Бейне"},
		{"All files", "Все файлы", "Барлық файлдар"},
		/* player */
		{"Choose a file in the queue: its picture is shown here", "Выберите файл в очереди: здесь будет его картинка", "Кезектен файл таңдаңыз: суреті осында көрінеді"},
		{"First frame (Home)", "Первый кадр (Home)", "Бірінші кадр (Home)"},
		{"Play backwards (J; again: faster)", "Назад (J; ещё раз — быстрее)", "Кері ойнату (J; тағы — жылдамырақ)"},
		{"One frame back (←; Shift + ←: ten)", "Кадр назад (←; Shift + ← — десять)", "Бір кадр артқа (←; Shift + ← — он)"},
		{"Play / pause (Space)", "Воспроизведение / пауза (Пробел)", "Ойнату / кідірту (Бос орын)"},
		{"One frame forward (→; Shift + →: ten)", "Кадр вперёд (→; Shift + → — десять)", "Бір кадр алға (→; Shift + → — он)"},
		{"Play forward (L; again: faster)", "Вперёд (L; ещё раз — быстрее)", "Алға ойнату (L; тағы — жылдамырақ)"},
		{"Last frame (End)", "Последний кадр (End)", "Соңғы кадр (End)"},
		{"In point here (I); Alt + I: from the start", "In здесь (I); Alt + I — с начала", "In осында (I); Alt + I — басынан"},
		{"Out point here (O); Alt + O: to the end", "Out здесь (O); Alt + O — до конца", "Out осында (O); Alt + O — соңына дейін"},
		{"Whole file: in and out cleared (Alt + I, Alt + O)", "Весь файл: in и out сброшены (Alt + I, Alt + O)", "Бүкіл файл: in мен out тазартылды (Alt + I, Alt + O)"},
		{"In", "In", "In"},
		{"Out", "Out", "Out"},
		{"Whole file", "Весь файл", "Бүкіл файл"},
		{"frame", "кадр", "кадр"},
		{"Keys: Space — play / pause; J K L — back / pause / forward (again — faster); ← → — a frame, with Shift — ten; I / O — in / out, Alt + I / Alt + O — clear; Home / End — first / last frame. Only the range from in to out is encoded, exact to the frame.",
		 "Клавиши: Пробел — пуск / пауза; J K L — назад / пауза / вперёд (повторно — быстрее); ← → — кадр, с Shift — десять; I / O — in / out, Alt + I / Alt + O — сбросить; Home / End — первый / последний кадр. Кодируется только отрезок от in до out, точно по кадрам.",
		 "Пернелер: Бос орын — ойнату / кідірту; J K L — артқа / кідірту / алға (қайта басу — жылдамырақ); ← → — бір кадр, Shift-пен — он; I / O — in / out, Alt + I / Alt + O — тазарту; Home / End — бірінші / соңғы кадр. Тек in мен out арасындағы кесінді кадрға дәл кодталады."},
		/* the engine's errors and notes */
		{"the file does not open", "файл не открывается", "файл ашылмайды"},
		{"the file is not a video", "файл не является видео", "файл бейне емес"},
		{"no video in the file", "в файле нет видео", "файлда бейне жоқ"},
		{"not readable", "не читается", "оқылмайды"},
		{"the out point is before the in point", "out раньше in", "out in-нен бұрын"},
		{"cancelled", "отменено", "болдырылмады"},
		{"the sound could not be read for loudness", "звук не прочитан для замера громкости", "қаттылықты өлшеуге дыбыс оқылмады"},
		{"the MKV writer is not available", "запись MKV недоступна", "MKV жазу қолжетімсіз"},
		{"no H.264 encoder opens", "не открывается ни один кодер H.264", "бірде-бір H.264 кодері ашылмайды"},
		{"no sound encoder", "нет кодера звука", "дыбыс кодері жоқ"},
		{"the sound encoder did not open", "кодер звука не открылся", "дыбыс кодері ашылмады"},
		{"the file cannot be written", "файл нельзя записать", "файлды жазу мүмкін емес"},
		{"the file header could not be written", "не записан заголовок файла", "файл тақырыбы жазылмады"},
		{"the picture filters are not available", "фильтры картинки недоступны", "сурет сүзгілері қолжетімсіз"},
		{"the picture filters could not be set up", "фильтры картинки не настроились", "сурет сүзгілері бапталмады"},
		{"the picture filter refused a frame", "фильтр картинки не принял кадр", "сурет сүзгісі кадрды қабылдамады"},
		{"no picture in the range", "в отрезке нет картинки", "кесіндіде сурет жоқ"},
		{"the encoder refused a frame", "кодер не принял кадр", "кодер кадрды қабылдамады"},
		{"writing the file failed (disk full?)", "запись файла не удалась (диск заполнен?)", "файлды жазу сәтсіз (диск толы ма?)"},
		{"the sound encoder refused a frame", "кодер звука не принял кадр", "дыбыс кодері кадрды қабылдамады"},
		{"out of memory", "не хватает памяти", "жад жетпейді"},
		{"the file could not be finished", "файл не дописан", "файл аяқталмады"},
		{"the finished file could not be renamed", "готовый файл не переименован", "дайын файлдың аты өзгертілмеді"},
		{"the sound cannot be resampled", "звук не пересчитывается в 48 кГц", "дыбыс 48 кГц-ке ауыстырылмайды"},
		{"no decoder for", "нет декодера для", "декодер жоқ:"},
		{"the decoder did not open", "декодер не открылся", "декодер ашылмады"},
		{"loudness gain limited by the peak", "усиление громкости ограничено пиком", "қаттылықты күшейту шыңмен шектелді"},
		{"the source has alpha: ProRes 4444 keeps it", "у исходника есть альфа-канал: он сохранён в ProRes 4444", "бастапқыда альфа-арна бар: ол ProRes 4444-те сақталды"},
		{"ProRes 4444 is not available here", "ProRes 4444 здесь недоступен", "ProRes 4444 мұнда қолжетімсіз"},
		{"Files with an alpha channel (graphics) go to ProRes 4444 with their alpha, in a .mov.", "Файлы с альфа-каналом (графика) кодируются в ProRes 4444 с альфой, в .mov.", "Альфа-арнасы бар файлдар (графика) ProRes 4444-ке альфасымен, .mov ішіне кодталады."},
		{"silence: no loudness gain", "тишина: громкость не менялась", "тыныштық: қаттылық өзгермеді"},
		{"the sound could not be decoded: the file gets silence", "звук не декодируется: в файле будет тишина",
		 "дыбыс декодталмайды: файлда тыныштық болады"},
		{"encoder not available here", "кодер здесь недоступен", "кодер мұнда қолжетімсіз"},
		{"the chosen encoder did not open here", "выбранный кодер здесь не открылся", "таңдалған кодер мұнда ашылмады"},
	};
	static const QHash<QString, std::pair<QString, QString>> table = [] {
		QHash<QString, std::pair<QString, QString>> t;
		for (const Entry &e : entries)
			t.insert(QString::fromUtf8(e.en), {QString::fromUtf8(e.ru), QString::fromUtf8(e.kk)});
		return t;
	}();
	return table;
}

inline QSet<QString> &MissingSet()
{
	static QSet<QString> missing;
	return missing;
}

/* texts asked for that the table does not have */
inline QStringList Missing()
{
	return QStringList(MissingSet().begin(), MissingSet().end());
}

inline QString T(const char *en)
{
	const QString key = QString::fromUtf8(en);
	const auto &t = Table();
	auto it = t.find(key);
	if (it == t.end()) {
		/* «known beginning: detail» or «known beginning (detail)» */
		for (int cut = key.size() - 1; cut > 0; cut--) {
			if (key[cut] != ':' && !(key[cut] == ' ' && cut + 1 < key.size() && key[cut + 1] == '('))
				continue;
			auto head = t.find(key.left(cut));
			if (head != t.end()) {
				const QString tail = key.mid(cut);
				if (Current() == "en")
					return key;
				return (Current() == "ru" ? head->first : head->second) + tail;
			}
		}
		MissingSet().insert(key);
		return key;
	}
	if (Current() == "ru")
		return it->first;
	if (Current() == "kk")
		return it->second;
	return key;
}

} // namespace texts

using texts::T;
