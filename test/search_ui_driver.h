// Compiled only into the isolated acceptance preview. Never run against a production root.
#pragma once
#ifdef JUSTDID_ISOLATED_ACCESS_TEST
#include "core/DataManager.h"
#include "core/SearchController.h"
#include "ui/viewmodels/TimelineViewModel.h"
#include "ui/security/AppAccessController.h"
#include <QDate>
#include <QDir>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QInputMethodEvent>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSaveFile>
#include <QTest>
#include <QSet>
#include <QUuid>
#include <functional>

static bool seedSearchUiTest(DataManager &data, QString *error = nullptr)
{
    QMap<int,QString> paths; QSet<int> covering;
    if (!data.searchInventory(paths,covering) || !paths.isEmpty() || !covering.isEmpty()) {
        if (error) *error=QStringLiteral("SEARCH_UI_FIXTURE_NOT_EMPTY");
        return false;
    }
    const auto add=[&](QDate date,const QString &time,const QString &body){
        if (data.addRecord(date.year(),date.month(),date.day(),time,body)==ErrorCode::Success) return true;
        if (error) *error=QStringLiteral("SEARCH_UI_SEED_FAILED");
        return false;
    };
    for (int i=0;i<33;++i) {
        if (!add(QDate(2026,1,1).addDays(i),"08:10",QStringLiteral("pageprobe synthetic day %1").arg(i)))return false;
    }
    return add(QDate(2026,3,1),"09:10",QStringLiteral("SQLite FTS5 \u4f60\u597d\u4e16\u754c <img src=x>"))
        && add(QDate(2026,3,1),"10:10",QStringLiteral("FTS5 synthetic repeated"))
        && add(QDate(2026,3,2),"08:10",QStringLiteral("amber cobalt synthetic partial"))
        && add(QDate(2026,3,3),"08:10",QStringLiteral("OpenGL C++ synthetic technical terms"))
        && add(QDate(2026,3,1),"13:10",QStringLiteral("rankprobe full phrase"))
        && add(QDate(2026,3,3),"13:10",QStringLiteral("rankprobe phrase full"));
}

static int runSearchUiTest(QGuiApplication &, QQmlApplicationEngine &engine, SearchController &search,
                           DataManager &data, TimelineViewModel &timeline, AppAccessController &access)
{
    QSaveFile out(QDir::current().absoluteFilePath("search-ui-test.txt"));
    if (!out.open(QIODevice::WriteOnly)) return 1;
    auto *window=engine.rootObjects().isEmpty()?nullptr:qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    const auto rec=[&](bool ok,const char *name){out.write(ok?"PASS ":"FAIL ");out.write(name);out.write("\n");return ok;};
#define SEARCH_UI(expr) do { if(!rec(bool(expr),#expr)){out.commit();return 1;} } while(false)
    SEARCH_UI(window);
    // ListView delegates are visually parented to the popup overlay rather than
    // necessarily appearing in the window's QObject ownership hierarchy.
    const std::function<QQuickItem *(QQuickItem *,const QString &)> findVisual =
        [&](QQuickItem *root,const QString &name)->QQuickItem * {
            if (!root) return nullptr;
            if (root->objectName()==name && root->isVisible()) return root;
            for (QQuickItem *child:root->childItems())
                if (auto *match=findVisual(child,name)) return match;
            return nullptr;
        };
    const auto item=[&](const char *name)->QObject * {
        const QString key=QString::fromLatin1(name);
        if (auto *visual=findVisual(window->contentItem(),key)) return visual;
        return window->findChild<QObject*>(key);
    };
    const auto wait=[&](const std::function<bool()> &condition,int timeout=15000){
        QElapsedTimer timer;timer.start();while(!condition()&&timer.elapsed()<timeout)QTest::qWait(15);return condition();
    };
    const auto click=[&](const char *name){
        auto *q=qobject_cast<QQuickItem*>(item(name));if(!q||!q->isEnabled()||!q->isVisible())return false;
        QTest::mouseClick(window,Qt::LeftButton,Qt::NoModifier,q->mapToScene(q->boundingRect().center()).toPoint());return true;
    };
    const auto hitDate=[&](int date){for(const auto &v:search.results())if(v.toMap().value("date").toInt()==date)return true;return false;};
    const auto query=[&](const QString &text){
        if(!click("diarySearchInput"))return false;
        auto *field=item("diarySearchInput");if(!field)return false;
        QTest::keyClick(window,Qt::Key_A,Qt::ControlModifier);
        QInputMethodEvent event;event.setCommitString(text);QCoreApplication::sendEvent(field,&event);
        return wait([&]{return search.query()==text&&!search.searching();});
    };
    const auto reset=[&]{
        if(auto *field=qobject_cast<QQuickItem*>(item("diarySearchInput"))){field->forceActiveFocus();QTest::keyClick(window,Qt::Key_Escape);}
        return wait([&]{return search.query().isEmpty()&&search.results().isEmpty();});
    };
    const auto screenshot=[&](const QString &name){return window->grabWindow().save(QDir::current().absoluteFilePath(name));};
    SEARCH_UI(wait([&]{return search.available()&&search.initialized();}));
    SEARCH_UI(search.pendingCount()==36 && search.results().isEmpty() && !search.updating());
    SEARCH_UI(item("diarySearchInput") && item("updateSearchIndexButton"));
    SEARCH_UI(screenshot("search-before-index.png"));
    SEARCH_UI(click("updateSearchIndexButton"));
    SEARCH_UI(wait([&]{return !search.updating() && search.pendingCount()==0;},30000));
    SEARCH_UI(search.available() && search.error().isEmpty());
    // Genuine IME composition must not start a query until committed.
    SEARCH_UI(click("diarySearchInput"));
    {
        auto *field=item("diarySearchInput");SEARCH_UI(field);
        QInputMethodEvent preedit(QStringLiteral("nihao"),{});QCoreApplication::sendEvent(field,&preedit);
        QTest::qWait(250);SEARCH_UI(search.query().isEmpty()&&search.results().isEmpty());
        QInputMethodEvent commit;commit.setCommitString(QStringLiteral("\u4f60\u597d\u4e16\u754c"));QCoreApplication::sendEvent(field,&commit);
        QTest::qWait(60);SEARCH_UI(search.query().isEmpty());
        SEARCH_UI(wait([&]{return search.query()==QStringLiteral("\u4f60\u597d\u4e16\u754c")&&!search.searching();}));
        SEARCH_UI(search.results().size()==1 && hitDate(20260301));
        SEARCH_UI(screenshot("search-chinese.png"));
    }
    SEARCH_UI(reset());
    SEARCH_UI(query(QStringLiteral("FTS5")) && search.results().size()==1 && hitDate(20260301));
    SEARCH_UI(!search.results().first().toMap().value("highlights").toList().isEmpty());
    SEARCH_UI(screenshot("search-technical.png"));
    SEARCH_UI(wait([&]{return item("diarySearchSummary_0")!=nullptr;}));
    { const auto summary=item("diarySearchSummary_0"); const auto formatted=summary->property("formatted").toMap();
      SEARCH_UI(formatted.value("plain").toString().contains("FTS5"));
      SEARCH_UI(formatted.value("width").toReal()<=summary->property("width").toReal());
      SEARCH_UI(summary->property("height").toReal()+0.5>=summary->property("contentHeight").toReal());
      SEARCH_UI(!formatted.value("html").toString().contains("<img")); }
    SEARCH_UI(wait([&]{return findVisual(window->contentItem(),QStringLiteral("diarySearchResult_0"))!=nullptr;}));
    SEARCH_UI(click("diarySearchResult_0"));
    SEARCH_UI(wait([&]{return timeline.selectedYear()==2026&&timeline.selectedMonth()==3&&timeline.selectedDay()==1;}));
    SEARCH_UI(search.query().isEmpty() && search.results().isEmpty());
    SEARCH_UI(query(QStringLiteral("amber cobalt missingword")) && search.partial() && hitDate(20260302));
    SEARCH_UI(screenshot("search-partial.png"));
    SEARCH_UI(reset());
    SEARCH_UI(query(QStringLiteral("rankprobe full phrase"))&&search.results().size()==2);
    SEARCH_UI(search.results().first().toMap().value("date").toInt()==20260301);
    SEARCH_UI(search.results().first().toMap().value("tier").toInt()==4);
    SEARCH_UI(reset());
    SEARCH_UI(query(QStringLiteral("pageprobe"))&&search.results().size()==30);
    SEARCH_UI(!findVisual(window->contentItem(),QStringLiteral("searchLoadMore")));
    {QSet<int> dates;for(const auto &v:search.results())dates.insert(v.toMap().value("date").toInt());SEARCH_UI(dates.size()==30);}
    const auto beforeResize=search.results();
    window->resize(560,520);QTest::qWait(100);
    SEARCH_UI(search.results()==beforeResize&&!search.searching());
    auto *summary=item("diarySearchSummary_0");SEARCH_UI(summary);
    SEARCH_UI(summary->property("formatted").toMap().value("width").toReal()<=summary->property("width").toReal());
    SEARCH_UI(reset());
    SEARCH_UI(query(QStringLiteral("OpenGL"))&&hitDate(20260303));
    QTest::keyClick(window,Qt::Key_Down);QTest::keyClick(window,Qt::Key_Return);
    SEARCH_UI(wait([&]{return timeline.selectedYear()==2026&&timeline.selectedMonth()==3&&timeline.selectedDay()==3;}));
    // The successful sync and subsequent local write invalidate a whole day
    // immediately; the button alone consumes the persisted pending entries.
    SEARCH_UI(query(QStringLiteral("FTS5"))&&hitDate(20260301));
    {
        QMap<QDate,QList<DailyRecord>> records;
        records[QDate(2026,3,1)]={{"11:11",QStringLiteral("syncprobe synthetic incoming")}};
        SEARCH_UI(data.mergeRecords(records,QStringLiteral("search-ui-")+QUuid::createUuid().toString(QUuid::WithoutBraces))==ErrorCode::Success);
    }
    SEARCH_UI(wait([&]{return search.pendingCount()==1&&search.results().isEmpty()&&search.query().isEmpty();}));
    SEARCH_UI(query(QStringLiteral("FTS5"))&&!hitDate(20260301));
    SEARCH_UI(reset());SEARCH_UI(click("updateSearchIndexButton"));
    SEARCH_UI(wait([&]{return !search.updating()&&search.pendingCount()==0;}));
    SEARCH_UI(query(QStringLiteral("syncprobe"))&&hitDate(20260301));
    SEARCH_UI(data.addRecord(2026,3,1,"12:12","localprobe synthetic update")==ErrorCode::Success);
    // Local writes update the affected day immediately, unlike phone batches.
    SEARCH_UI(wait([&]{return search.pendingCount()==0&&search.results().isEmpty();}));
    SEARCH_UI(query(QStringLiteral("localprobe"))&&hitDate(20260301));
    window->resize(560,520);QTest::qWait(100);SEARCH_UI(screenshot("search-minimum-window.png"));
    SEARCH_UI(access.enableProtection("123456","123456"));
    // Keep the result popup open: a native session lock or idle timeout must
    // clear results even without a click outside that first closes the popup.
    access.lock();
    SEARCH_UI(wait([&]{return access.locked();}));
    SEARCH_UI(wait([&]{return search.results().isEmpty()&&search.query().isEmpty();}));
    SEARCH_UI(wait([&]{return !findVisual(window->contentItem(),QStringLiteral("diarySearchInput"));}));
    SEARCH_UI(screenshot("search-locked.png"));
    SEARCH_UI(access.unlock("123456"));
    SEARCH_UI(wait([&]{return item("diarySearchInput")&&search.available();}));
    SEARCH_UI(item("diarySearchInput")->property("text").toString().isEmpty());
    SEARCH_UI(data.clearDate(2026,3,1));
    // Local cleanup synchronously removes the indexed day as well.
    SEARCH_UI(wait([&]{return !search.updating()&&search.pendingCount()==0;}));
    SEARCH_UI(query(QStringLiteral("localprobe"))&&!hitDate(20260301));
    SEARCH_UI(reset());
    out.commit();
#undef SEARCH_UI
    return 0;
}
#endif
