/* MyOBS Encoder - prepares clips for the show: drop files, choose a preset, press Start.
 *
 * A program of its own (MyOBS itself never encodes): one window, one running copy. A second start (or
 * MyOBS's «Encode to the working codec…») hands its files over through encoder_link.hpp and ends.
 *   myobs-encoder.exe [files...]
 *   myobs-encoder.exe --demo-screenshots <dir> [--lang en|ru|kk]   (CI: pictures of the window and checks) */
#include "encoder_link.hpp"
#include "synth.hpp"
#include "texts.hpp"
#include "theme.hpp"
#include "window.hpp"

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QIcon>
#include <QLocalServer>
#include <QLocalSocket>
#include <QStandardPaths>
#include <QTextStream>
#include <QTimer>

extern "C" {
#include <libavutil/log.h>
}

#include <memory>

namespace {

/* ---- the CI demo: the window with a queue at work and the player with in / out, and its checks ---- */
class Demo {
public:
	Demo(encui::Window *w, QString dir) : w_(w), dir_(std::move(dir))
	{
		const QString logs = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/MyOBS/logs";
		QDir().mkpath(logs);
		scale_ = QString::number((int)std::lround(qEnvironmentVariable("QT_SCALE_FACTOR", "1").toDouble() * 100));
		log_.setFileName(logs + QString("/encoder-demo-%1-%2.txt").arg(texts::Language(), scale_));
		log_.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text);
	}

	int Run()
	{
		QDir().mkpath(dir_);
		const QString src = QDir::tempPath() + "/myobs-encoder-demo";
		QDir(src).removeRecursively();
		QDir().mkpath(src);
		Line("demo encoder: making sources in " + src);
		struct S {
			const char *name;
			int w, h, num, den;
			double sec;
			bool interlaced;
			int drop, rate;
			const char *container;
		};
		const S sources[] = {{"interview_1080i25.mkv", 1920, 1080, 25, 1, 6.0, true, 0, 48000, "matroska"},
				     {"phone_vfr_2997.mov", 1280, 720, 30000, 1001, 5.0, false, 6, 44100, "mov"},
				     {"logo_loop_1080p50.mp4", 1920, 1080, 50, 1, 4.0, false, 0, 48000, "mp4"}};
		QStringList files;
		for (const S &s : sources) {
			myobs::enc::SynthOptions o;
			o.width = s.w;
			o.height = s.h;
			o.fpsNum = s.num;
			o.fpsDen = s.den;
			o.seconds = s.sec;
			o.interlaced = s.interlaced;
			o.dropEvery = s.drop;
			o.audioRate = s.rate;
			o.container = s.container;
			const QString path = src + "/" + s.name;
			std::string err;
			Check(myobs::enc::MakeSynthetic(path.toStdString(), o, &err), QString("source %1 written %2").arg(s.name, QString::fromStdString(err)));
			files << path;
		}

		w_->setAttribute(Qt::WA_DontShowOnScreen); /* drawn at its size whatever the CI screen is */
		w_->resize(1320, 820);
		w_->show();
		Pump(300);
		myobs::enclink::Status st;
		st.running = true;
		st.width = 1920;
		st.height = 1080;
		st.fpsNum = 50;
		st.fpsDen = 1;
		w_->SetDemoStatus(st);
		w_->AddFiles(files);
		/* the third file: in / out set in the player (I / O keys) */
		w_->SelectRow(2);
		Pump(400);
		encui::Player *p = w_->PlayerRef();
		Key(Qt::Key_End);
		Key(Qt::Key_Home);
		for (int i = 0; i < 4; i++)
			Key(Qt::Key_Right, Qt::ShiftModifier); /* 40 */
		Key(Qt::Key_Left);                             /* 39 */
		Key(Qt::Key_I);
		Check(p->In() == 39, QString("player keys: Home, Shift+→ x4, ← and I put the in point on frame 39 (%1)").arg(p->In()));
		for (int i = 0; i < 12; i++)
			Key(Qt::Key_Right, Qt::ShiftModifier);
		Key(Qt::Key_O);
		Check(p->Out() == 159, QString("player keys: O puts the out point on frame 159 (%1)").arg(p->Out()));
		Key(Qt::Key_O, Qt::AltModifier);
		Check(p->Out() == -1, "player keys: Alt+O clears the out point");
		Key(Qt::Key_O);
		Key(Qt::Key_L);
		Key(Qt::Key_L);
		Check(p->Speed() == 2, QString("player keys: L twice plays forward at 2x (%1)").arg(p->Speed()));
		Key(Qt::Key_J);
		Check(p->Speed() == -1, QString("player keys: J plays backwards (%1)").arg(p->Speed()));
		Key(Qt::Key_K);
		Check(p->Speed() == 0, "player keys: K pauses");
		Key(Qt::Key_Space);
		Check(p->Speed() == 1, "player keys: Space plays");
		Key(Qt::Key_Space);
		Key(Qt::Key_Left, Qt::ShiftModifier);
		Key(Qt::Key_Left, Qt::ShiftModifier);
		const myobs::enc::Item third = w_->QueueRef().Snapshot().at(2);
		Check(third.inFrame == 39 && third.outFrame == 159, QString("the queue keeps the player's in / out (%1..%2)").arg(third.inFrame).arg(third.outFrame));

		/* the rows reorder the queue: the table drags internally and the drop puts the file at its new place
		 * (the drop handler and the row menu both call MoveRow) */
		{
			auto *table = w_->Table();
			Check(table->dragDropMode() == QAbstractItemView::InternalMove && table->dragEnabled(),
			      "the queue: rows can be dragged to reorder");
			const auto before = w_->QueueRef().Snapshot();
			const bool moved = w_->MoveRow(2, 0); /* the last file to the front */
			Pump(200);
			const auto after = w_->QueueRef().Snapshot();
			Check(moved && after.size() == before.size() && after[0].id == before[2].id && after[1].id == before[0].id &&
				      after[2].id == before[1].id,
			      "the queue: a row dragged to the top runs first, the others keep their order");
			Check(w_->MoveRow(0, 2) && w_->QueueRef().Snapshot().at(2).id == before[2].id,
			      "the queue: dragged back, the order is as it was");
			Pump(200);
		}

		/* the queue at work */
		w_->StartQueue(false);
		QElapsedTimer t;
		t.start();
		bool shotRunning = false;
		while (t.elapsed() < 240000) {
			Pump(100);
			const auto items = w_->QueueRef().Snapshot();
			if (!shotRunning && items.size() == 3 && items[0].state == myobs::enc::State::Done && items[1].state == myobs::enc::State::Running &&
			    items[1].progress.fraction > 0.25) {
				w_->SelectRow(2);
				Pump(600);
				Shot("queue");
				shotRunning = true;
			}
			if (!w_->QueueRef().Running() && !w_->QueueRef().Busy())
				break;
		}
		Check(shotRunning, "the queue was caught at work (first file done, second running)");
		int good = 0;
		for (const auto &it : w_->QueueRef().Snapshot()) {
			const myobs::enc::MediaInfo m = myobs::enc::Probe(it.output);
			if (it.state == myobs::enc::State::Done && myobs::enc::IsWorkingCodec(m))
				good++;
			Line(QString("demo encoder: %1 -> %2, state %3 %4").arg(QString::fromStdString(it.input), QString::fromStdString(it.output))
				     .arg((int)it.state)
				     .arg(QString::fromStdString(it.error)));
		}
		Check(good == 3, QString("the queue of 3 files: all in the working codec (%1)").arg(good));
		const auto third2 = w_->QueueRef().Snapshot().at(2);
		Check(third2.result.frames == 121, QString("the third file holds exactly in..out: 121 frames (%1)").arg(third2.result.frames));

		/* the player: the third file with its in / out, the head inside */
		w_->SelectRow(2);
		Pump(300);
		Pump(800);
		Shot("player");
		CheckCut("queue and player");

		/* MyOBS on air: the warning on top */
		st.record = true;
		st.stream = true;
		w_->SetDemoStatus(st);
		Pump(300);
		Check(w_->OnAirShown(), "MyOBS on air: the warning is shown");
		Shot("onair");
		CheckCut("on-air warning");
		const QStringList missing = texts::Missing();
		Check(missing.isEmpty(), "every text has its translation" + (missing.isEmpty() ? QString() : ": " + missing.join(" | ")));
		Line(QString("demo encoder finished: %1 checks failed").arg(failed_));
		return 0;
	}

private:
	void Pump(int ms)
	{
		QElapsedTimer t;
		t.start();
		while (t.elapsed() < ms)
			QApplication::processEvents(QEventLoop::AllEvents, 20);
	}
	void Key(int key, Qt::KeyboardModifiers mods = Qt::NoModifier)
	{
		w_->PlayerRef()->Key(key, mods);
		Pump(40);
	}
	void Line(const QString &s)
	{
		QTextStream(&log_) << s << "\n";
		log_.flush();
		std::printf("%s\n", s.toUtf8().constData());
		std::fflush(stdout);
	}
	void Check(bool ok, const QString &what)
	{
		if (!ok)
			failed_++;
		Line(QString("demo check %1: encoder %2 [%3, %4 %]").arg(ok ? "OK" : "FAIL", what, texts::Language(), scale_));
	}
	void CheckCut(const QString &what)
	{
		const QStringList cut = encui::CutTexts(w_);
		Check(cut.isEmpty(), "nothing cut (" + what + ")" + (cut.isEmpty() ? QString() : ": " + cut.join(" | ")));
	}
	void Shot(const QString &name)
	{
		const QString path = dir_ + QString("/encoder_%1_%2.png").arg(name, scale_);
		const bool ok = w_->grab().save(path);
		Line(QString("demo encoder: screenshot %1 %2").arg(path, ok ? "saved" : "NOT saved"));
	}

	encui::Window *w_;
	QString dir_, scale_;
	QFile log_;
	int failed_ = 0;
};

} // namespace

int main(int argc, char *argv[])
{
	QApplication app(argc, argv);
	QString demoDir, lang;
	QStringList files;
	bool smoke = false;
	const QStringList args = QCoreApplication::arguments();
	for (int i = 1; i < args.size(); i++) {
		if (args[i] == "--demo-screenshots" && i + 1 < args.size())
			demoDir = args[++i];
		else if (args[i] == "--smoke-test")
			smoke = true;
		else if (args[i] == "--lang" && i + 1 < args.size())
			lang = args[++i];
		else if (!args[i].startsWith("--"))
			files << args[i];
	}
	QApplication::setOrganizationName(demoDir.isEmpty() && !smoke ? "MyOBS" : "MyOBS-demo");
	QApplication::setApplicationName("MyOBS Encoder");
	av_log_set_level(AV_LOG_ERROR);

	/* one running copy: a second start hands its files over and ends */
	std::unique_ptr<QLocalServer> server;
	if (demoDir.isEmpty() && !smoke) {
		const QString name = myobs::enclink::ServerName();
		QLocalSocket probe;
		probe.connectToServer(name);
		if (probe.waitForConnected(300)) {
			if (!files.isEmpty()) {
				QList<myobs::enclink::RequestFile> list;
				for (const QString &f : files) {
					myobs::enclink::RequestFile r;
					r.path = QFileInfo(f).absoluteFilePath();
					list << r;
				}
				myobs::enclink::WriteRequest(list);
			}
			probe.write("wake\n");
			probe.flush();
			probe.waitForBytesWritten(300);
			return 0;
		}
		QLocalServer::removeServer(name);
		server = std::make_unique<QLocalServer>();
		server->listen(name);
	}

	texts::SetLanguage(lang.isEmpty() ? texts::StartLanguage() : lang);
	theme::ApplyDark(app);
	theme::QtTexts qtTexts(texts::Language());
	if (texts::Language() != "en")
		app.installTranslator(&qtTexts);
	QIcon icon;
	for (int s : {16, 32, 48, 256})
		icon.addFile(QString(":/icons/encoder_%1.png").arg(s), QSize(s, s));
	app.setWindowIcon(icon);

	encui::Window window;
	if (server)
		QObject::connect(server.get(), &QLocalServer::newConnection, &window, [&window, s = server.get()]() {
			while (QLocalSocket *c = s->nextPendingConnection()) {
				QObject::connect(c, &QLocalSocket::disconnected, c, &QObject::deleteLater);
				QObject::connect(c, &QLocalSocket::readyRead, &window, [&window, c]() {
					if (!c->canReadLine())
						return;
					c->readAll();
					c->write("ok\n");
					c->flush();
					QTimer::singleShot(0, &window, [&window]() {
						window.TakeRequests();
						if (window.isMinimized())
							window.showNormal();
						window.raise();
						window.activateWindow();
					});
				});
			}
		});

	if (!demoDir.isEmpty()) {
		Demo demo(&window, demoDir);
		return demo.Run();
	}
	if (smoke) { /* the installer check: the installed program reaches its window and ends */
		window.setAttribute(Qt::WA_DontShowOnScreen);
		window.show();
		QElapsedTimer t;
		t.start();
		while (t.elapsed() < 1500)
			QApplication::processEvents(QEventLoop::AllEvents, 50);
		const QString logs = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/MyOBS/logs";
		QDir().mkpath(logs);
		QFile f(logs + "/encoder-smoke.txt");
		if (f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text))
			QTextStream(&f) << "encoder smoke test: ok, window " << window.width() << "x" << window.height() << ", encoder here: "
					<< QString::fromStdString(myobs::enc::WorkingEncoderTitle(myobs::enc::Settings())) << "\n";
		return 0;
	}
	window.show();
	window.AddFiles(files);
	window.TakeRequests();
	return app.exec();
}
