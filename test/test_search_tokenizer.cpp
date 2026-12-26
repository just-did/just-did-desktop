#include "core/SearchTokenizer.h"
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QRegularExpression>
#include <cstdio>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while(false)

bool has(const QVector<SearchToken> &tokens, const QString &text)
{
    for (const auto &token : tokens)
        if (token.encoded == SearchTokenizer::encodeWord(text)) return true;
    return false;
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    SearchTokenizer tokenizer;
    if (!tokenizer.ready()) std::fprintf(stderr, "%s\n", tokenizer.error().toUtf8().constData());
    CHECK(tokenizer.ready());
    const QString sample = QString::fromUtf8(u8"😀中国科学院计算所，getPlanV2 C++ C# HTTPServer Qt6 1.2.3 std::vector https://host");
    const auto tokens = tokenizer.tokenize(sample);
    CHECK(!tokens.main.isEmpty() && !tokens.expanded.isEmpty());
    CHECK(has(tokens.expanded, QString::fromUtf8(u8"中国")));
    CHECK(has(tokens.expanded, QString::fromUtf8(u8"科学")));
    CHECK(has(tokens.main, "getPlanV2"));
    CHECK(has(tokens.expanded, "Plan"));
    CHECK(has(tokens.main, "C++"));
    CHECK(has(tokens.main, "C#"));
    CHECK(has(tokens.main, "HTTPServer"));
    CHECK(has(tokens.expanded, "HTTP"));
    CHECK(has(tokens.expanded, "Server"));
    CHECK(has(tokens.main, "Qt6"));
    CHECK(has(tokens.expanded, "Qt"));
    CHECK(has(tokens.main, "1.2.3"));
    CHECK(has(tokens.main, "std::vector"));
    CHECK(has(tokens.expanded, "vector"));
    CHECK(has(tokens.main, "https://host"));
    for (const auto &group : {tokens.main, tokens.expanded}) {
        for (const auto &t : group) {
            CHECK(t.start >= 2 && t.length > 0 && t.start+t.length <= sample.size());
            CHECK(sample.mid(t.start, t.length) == t.text);
            CHECK(QRegularExpression(QStringLiteral("\\Aw[0-9a-f]+\\z")).match(t.encoded).hasMatch());
        }
    }
    CHECK(SearchTokenizer::encodeWord("Qt") == SearchTokenizer::encodeWord("qt"));
    CHECK(tokenizer.tokenize("... !!! 😀").main.isEmpty());
    // Unknown Han characters and long inputs must still be represented by
    // complete, contiguous source ranges rather than lossy substrings.
    const QString unknown = QString::fromUtf8(u8"龘靐齉鱻𠀀");
    const QString longHan(4096, QChar(0x9f98));
    for (const auto &input : {unknown, longHan}) {
        const auto segmented = tokenizer.tokenize(input).main;
        int next = 0;
        for (const auto &token : segmented) {
            CHECK(token.start == next && token.length > 0);
            CHECK(token.text == input.mid(token.start, token.length));
            next += token.length;
        }
        CHECK(next == input.size());
    }
    const QString longIdentifier(4096, QChar('a'));
    const auto longTokens = tokenizer.tokenize(longIdentifier);
    CHECK(longTokens.main.size() == 1 && longTokens.main.first().text == longIdentifier);

    // A wrong or missing package must fail rather than silently sharing the
    // already-loaded valid model. The real dictionary remains untouched.
    QTemporaryDir temp;
    CHECK(temp.isValid());
    SearchTokenizer missing(temp.path());
    CHECK(!missing.ready() && !missing.error().isEmpty());
    QFile corrupted(temp.filePath("jieba.dict.utf8"));
    CHECK(corrupted.open(QIODevice::WriteOnly));
    CHECK(corrupted.write("bad-data") == 8);
    corrupted.close();
    SearchTokenizer invalid(temp.path());
    CHECK(!invalid.ready() && !invalid.error().isEmpty());
    CHECK(!invalid.tokenize(sample).main.size());
    CHECK(QFile::remove(corrupted.fileName()));
    // The dictionary is genuine but the HMM is corrupt: validation must
    // stop BEFORE invoking CppJieba's fatal-on-invalid-resource constructor.
    CHECK(QFile::copy(QDir(SearchTokenizer::defaultResourceDir()).filePath("jieba.dict.utf8"),
                      temp.filePath("jieba.dict.utf8")));
    QFile corruptedHmm(temp.filePath("hmm_model.utf8"));
    CHECK(corruptedHmm.open(QIODevice::WriteOnly));
    CHECK(corruptedHmm.write("bad-model") == 9);
    corruptedHmm.close();
    SearchTokenizer invalidHmm(temp.path());
    CHECK(!invalidHmm.ready() && invalidHmm.error() == "SEARCH_HMM_MODEL_MISSING_OR_INVALID");
    return 0;
}
