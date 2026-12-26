#include "SearchSummaryFormatter.h"
#include <QTextBoundaryFinder>
#include <QTextLayout>
#include <QTextOption>
#include <QTextCharFormat>
#include <algorithm>
#include <cmath>

namespace {
using Range = QPair<int,int>; // half-open UTF-16 offsets
QString escaped(QString text) {
    return text.toHtmlEscaped().replace(QLatin1Char(' '), QStringLiteral("&#160;"));
}
}
QVariantMap SearchSummaryFormatter::format(const QString &sentence, const QVariantList &ranges,
                                            bool omittedBefore, bool omittedAfter,
                                            const QFont &font, qreal width) const
{
    QString text=sentence;
    // Preserve UTF-16 offsets supplied by the backend, even for CRLF.
    for (QChar &ch : text)
        if (ch == QLatin1Char('\r') || ch == QLatin1Char('\n') || ch == QLatin1Char('\t')
            || ch == QChar(0x2028) || ch == QChar(0x2029)) ch=QLatin1Char(' ');
    const QString dots=QString(QChar(0x2026));
    const int n=int(text.size());
    QVector<int> bounds{0};
    QTextBoundaryFinder finder(QTextBoundaryFinder::Grapheme,text);
    finder.toStart();
    for (int i=finder.toNextBoundary(); i>=0; i=finder.toNextBoundary())
        if (i>bounds.back()) bounds.append(i);
    if (bounds.back()!=n) bounds.append(n);
    QVector<Range> raw;
    for (const auto &item:ranges) {
        const auto map=item.toMap();bool aOk=false,bOk=false;
        const int a=map.value("start").toInt(&aOk), len=map.value("length").toInt(&bOk);
        if(!aOk||!bOk||a<0||a>=n||len<=0) continue;
        const int end=a+std::min(len,n-a);
        const int l=*std::prev(std::upper_bound(bounds.begin(),bounds.end(),a));
        const int r=*std::lower_bound(bounds.begin(),bounds.end(),end);
        raw.append({l,r});
    }
    std::sort(raw.begin(),raw.end());
    QVector<Range> merged;
    for(const auto &r:raw) {
        if(!merged.isEmpty()&&r.first<=merged.back().second) merged.back().second=std::max(merged.back().second,r.second);
        else merged.append(r);
    }
    struct Slice { QString plain,html; QVariantList hits; qreal width=0; bool before=false,after=false; };
    auto slice=[&](int l,int r,bool rich) {
        Slice out;out.before=omittedBefore||l>0;out.after=omittedAfter||r<n;
        const QString body=text.mid(l,r-l);
        // A literal/previous omission marker is never duplicated at an edge.
        const QString prefix=out.before&&!body.startsWith(dots)?dots:QString();
        const QString suffix=out.after&&!body.endsWith(dots)?dots:QString();
        out.plain=prefix+body+suffix;
        QList<QTextLayout::FormatRange> formats;
        for(const auto &hit:merged) {
            const int a=std::max(l,hit.first), b=std::min(r,hit.second);
            if(a>=b)continue;
            QTextLayout::FormatRange fmt;fmt.start=int(prefix.size())+a-l;fmt.length=b-a;fmt.format.setFontWeight(QFont::Bold);
            formats.append(fmt);out.hits.append(QVariantMap{{"start",fmt.start},{"length",fmt.length}});
        }
        QTextLayout layout(out.plain,font);layout.setFormats(formats);
        QTextOption options;options.setWrapMode(QTextOption::NoWrap);layout.setTextOption(options);layout.beginLayout();
        auto line=layout.createLine();if(line.isValid()){line.setLineWidth(1000000);out.width=line.naturalTextWidth();}layout.endLayout();
        if(rich){
            int pos=0;
            for(const auto &hit:out.hits){const auto m=hit.toMap();const int a=m.value("start").toInt(),len=m.value("length").toInt();
                out.html+=escaped(out.plain.mid(pos,a-pos));
                out.html+=QStringLiteral("<b><span style=\"background-color:#E8F0FD;color:#275DBC\">")
                    +escaped(out.plain.mid(a,len))+QStringLiteral("</span></b>");pos=a+len;
            }
            out.html+=escaped(out.plain.mid(pos));
        }
        return out;
    };
    const qreal limit=std::isfinite(width)?std::max(qreal(0),width-1):0;
    int l=0,r=n;
    if(slice(l,r,false).width>limit) {
        // Prefer the longest matching span (ties preserve source order).
        Range anchor{0,0};
        for(const auto &hit:merged)if(hit.second-hit.first>anchor.second-anchor.first)anchor=hit;
        int left=int(std::lower_bound(bounds.begin(),bounds.end(),anchor.first)-bounds.begin());
        int right=int(std::lower_bound(bounds.begin(),bounds.end(),anchor.second)-bounds.begin());
        if(right==left&&right+1<bounds.size())++right;
        // If even the matched span is too wide, retain its longest fitting
        // grapheme prefix rather than replacing the whole match by an ellipsis.
        if(slice(bounds[left],bounds[right],false).width>limit) {
            int lo=left,hi=right;
            while(lo<hi){const int mid=(lo+hi+1)/2;if(slice(bounds[left],bounds[mid],false).width<=limit)lo=mid;else hi=mid-1;}
            right=lo;
        } else {
            // Grow around the match, alternating both sides; never split a
            // grapheme cluster. Bounded by the available pixel width.
            bool preferLeft=true;
            while(left>0||right+1<bounds.size()) {
                const bool canLeft=left>0&&slice(bounds[left-1],bounds[right],false).width<=limit;
                const bool canRight=right+1<bounds.size()&&slice(bounds[left],bounds[right+1],false).width<=limit;
                if(!canLeft&&!canRight)break;
                if(canLeft&&(!canRight||preferLeft))--left;else ++right;preferLeft=!preferLeft;
            }
        }
        l=bounds[left];r=bounds[right];
    }
    Slice out=slice(l,r,true);
    if(out.width>limit){out.plain.clear();out.html.clear();out.hits.clear();out.width=0;}
    return {{"plain",out.plain},{"html",out.html},{"highlights",out.hits},
            {"omittedBefore",out.before},{"omittedAfter",out.after},{"width",out.width}};
}
