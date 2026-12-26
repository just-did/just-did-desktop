#pragma once
#include <QObject>
#include <QFont>
#include <QVariantMap>
#include <QVariantList>

class SearchSummaryFormatter final : public QObject
{
    Q_OBJECT
public:
    using QObject::QObject;
    Q_INVOKABLE QVariantMap format(const QString &sentence, const QVariantList &ranges,
                                  bool omittedBefore, bool omittedAfter,
                                  const QFont &font, qreal width) const;
};
