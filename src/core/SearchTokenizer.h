#pragma once

#include <QString>
#include <QVector>
#include <memory>

struct SearchToken {
    QString text;
    QString encoded;
    int start = 0;
    int length = 0;
};

struct SearchTokenization {
    QVector<SearchToken> main;
    QVector<SearchToken> expanded;
    QString mainTerms() const;
    QString expandedTerms() const;
};

// Immutable dictionary/model, checked against the pinned source bytes.
// Returned offsets always refer to the original QString (UTF-16 code units).
class SearchTokenizer {
public:
    explicit SearchTokenizer(QString resourceDir = defaultResourceDir());
    bool ready() const { return static_cast<bool>(mModel); }
    QString error() const { return mError; }
    SearchTokenization tokenize(const QString &text) const;
    static QString encodeWord(const QString &word);
    static QString defaultResourceDir();
private:
    struct Model;
    std::shared_ptr<Model> mModel;
    QString mError;
};
