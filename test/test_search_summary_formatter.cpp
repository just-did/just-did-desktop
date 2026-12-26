#include "ui/SearchSummaryFormatter.h"
#include <QGuiApplication>
#include <QFont>
#include <QFontMetricsF>
#include <QFontDatabase>
#include <QTextBoundaryFinder>
#include <QTextDocument>
#include <cstdio>
#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"line %d: %s\n",__LINE__,#x);return 1;}}while(false)
static QVariantList range(int start,int length){return {QVariantMap{{"start",start},{"length",length}}};}
int main(int argc,char **argv){
    QGuiApplication app(argc,argv);
    QFontDatabase::addApplicationFont("C:/Windows/Fonts/segoeui.ttf");
    QFontDatabase::addApplicationFont("C:/Windows/Fonts/msyh.ttc");
    SearchSummaryFormatter formatter;
    QFont font(QStringLiteral("Microsoft YaHei UI"));font.setPixelSize(12);
    const auto match=QStringLiteral("OpenGL C++");
    const auto context=QStringLiteral("Long beginning before the technical keyword ")+match+QStringLiteral(" followed by a long ending.");
    auto wide=formatter.format(context,range(context.indexOf(match),match.size()),false,false,font,1000);
    CHECK(wide.value("plain").toString()==context);
    CHECK(!wide.value("omittedBefore").toBool()&&!wide.value("omittedAfter").toBool());
    auto narrow=formatter.format(context,range(context.indexOf(match),match.size()),false,false,font,135);
    if(!narrow.value("plain").toString().contains(match)) { QFont bold=font;bold.setBold(true);std::fprintf(stderr,"font px=%d match measured=%f plain=%s width=%f\n",font.pixelSize(),QFontMetricsF(bold).horizontalAdvance(match),qPrintable(narrow.value("plain").toString()),narrow.value("width").toReal()); }
    CHECK(narrow.value("plain").toString().contains(match));
    CHECK(narrow.value("plain").toString().startsWith(QChar(0x2026))&&narrow.value("plain").toString().endsWith(QChar(0x2026)));
    CHECK(narrow.value("width").toReal()<=135);
    QTextDocument actual;actual.setDocumentMargin(0);actual.setDefaultFont(font);actual.setHtml(narrow.value("html").toString());actual.setTextWidth(-1);
    CHECK(actual.idealWidth()<=136);
    const QString complex=QStringLiteral("left ")+QString::fromUtf8("\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x92\xbb")+QStringLiteral("e\u0301 <img src=x> right");
    const int emoji=complex.indexOf(QString::fromUtf8("\xf0\x9f\x91\xa9"));
    auto grapheme=formatter.format(complex,range(emoji+1,1),false,false,font,500);
    const auto hits=grapheme.value("highlights").toList();CHECK(hits.size()==1);
    auto hit=hits.front().toMap();CHECK(hit.value("start").toInt()==emoji&&hit.value("length").toInt()==5);
    CHECK(!grapheme.value("html").toString().contains("<img"));CHECK(grapheme.value("html").toString().contains("&lt;img"));
    const int combining=complex.indexOf(QStringLiteral("e\u0301"));
    auto combined=formatter.format(complex,range(combining+1,1),false,false,font,500);
    CHECK(combined.value("highlights").toList().first().toMap().value("length").toInt()==2);
    auto cropped=formatter.format(complex,range(emoji+1,1),true,true,font,75);
    CHECK(cropped.value("plain").toString().contains(complex.mid(emoji,5)));
    CHECK(cropped.value("width").toReal()<=75);
    auto newline=formatter.format(QStringLiteral("a\r\nb\tc"),range(3,1),true,true,font,500);
    CHECK(newline.value("plain").toString()==QStringLiteral("\u2026a  b c\u2026"));
    auto literal=formatter.format(QStringLiteral("\u2026hello\u2026"),range(1,5),true,true,font,500);
    CHECK(literal.value("plain").toString()==QStringLiteral("\u2026hello\u2026"));
    auto tiny=formatter.format(context,range(0,4),false,false,font,0);
    CHECK(tiny.value("plain").toString().isEmpty());
    auto longHit=formatter.format(QString(300,'W'),range(0,300),false,false,font,65);
    CHECK(!longHit.value("highlights").toList().isEmpty()&&longHit.value("width").toReal()<=65);
    return 0;
}
