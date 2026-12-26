#include "SearchTokenizer.h"
#include <cppjieba/MixSegment.hpp>
#include <cppjieba/QuerySegment.hpp>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QStringList>
#include <algorithm>
#include <limits>
#include <mutex>
#include <stdexcept>

namespace {
constexpr char DictionarySha[] = "6f7d4350e8861ef4139b2e3a6fad05430c19ae71f4b8378190edecac8aae2e6a";
constexpr char HmmSha[] = "f17790586ac86dd048c8adffed052c4bd2b28ed0682972c1275e59040c0589a7";

bool verifiedAsset(const QString &path, const QByteArray &sha, QByteArray &out)
{
    const QFileInfo info(path);
    if (!info.isFile() || info.isSymLink() || info.isJunction() || info.size() < 1
        || info.size() > 8 * 1024 * 1024) return false;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    out = file.readAll();
    return file.error() == QFileDevice::NoError && out.size() == info.size()
        && QCryptographicHash::hash(out, QCryptographicHash::Sha256).toHex() == sha;
}

bool writeAsset(const QString &path, const QByteArray &bytes)
{
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::NewOnly)
        && file.write(bytes) == bytes.size() && file.flush();
}

std::string utf8(const QString &text)
{
    const auto bytes = text.toUtf8();
    return std::string(bytes.constData(), static_cast<size_t>(bytes.size()));
}

char32_t runeAt(const QString &text, qsizetype i, int &width)
{
    const QChar high = text.at(i);
    if (high.isHighSurrogate() && i + 1 < text.size() && text.at(i + 1).isLowSurrogate()) {
        width = 2;
        return QChar::surrogateToUcs4(high, text.at(i + 1));
    }
    width = 1;
    return high.unicode();
}

bool han(char32_t c) { return QChar::script(c) == QChar::Script_Han; }
bool wordRune(char32_t c) {
    return !han(c) && (QChar::isLetterOrNumber(c) || QChar::isMark(c));
}

bool connector(char32_t c) {
    return c == U'.' || c == U'_' || c == U'-' || c == U'/' || c == U'\\' || c == U':'
        || c == U'+' || c == U'#' || c == U'@';
}

bool wordAt(const QString &s, qsizetype p)
{
    if (p >= s.size()) return false;
    int n = 0;
    return wordRune(runeAt(s, p, n));
}

QString terms(const QVector<SearchToken> &tokens)
{
    QStringList result;
    result.reserve(tokens.size());
    for (const auto &token : tokens) result.append(token.encoded);
    return result.join(' ');
}

void appendToken(QVector<SearchToken> &result, const QString &original, int start, int length)
{
    if (length <= 0 || start < 0 || start + length > original.size()) return;
    const QString word = original.mid(start, length);
    const auto encoded = SearchTokenizer::encodeWord(word);
    if (!encoded.isEmpty()) result.append({word, encoded, start, length});
}

// Preserve whole technical identifiers as primary tokens; add punctuation-,
// camelCase-, acronym- and letter/digit-separated terms for search mode.
void expandTechnical(QVector<SearchToken> &result, const QString &s, int first, int last)
{
    int start = first;
    auto flush = [&](int end) {
        if (end > start) appendToken(result, s, start, end - start);
    };
    for (int i = first; i < last;) {
        int width = 0;
        const auto cur = runeAt(s, i, width);
        if (!wordRune(cur)) {
            flush(i); start = i + width; i += width; continue;
        }
        if (i > start && width == 1) {
            const QChar prev = s.at(i - 1), now = s.at(i);
            const bool acronym = prev.isUpper() && now.isUpper() && i + 1 < last && s.at(i + 1).isLower();
            if ((prev.isLower() && now.isUpper()) || acronym
                || (prev.isDigit() != now.isDigit() && prev.isLetterOrNumber() && now.isLetterOrNumber())) {
                flush(i); start = i;
            }
        }
        i += width;
    }
    flush(last);
}
} // namespace

struct SearchTokenizer::Model {
    cppjieba::DictTrie dictionary;
    cppjieba::HMMModel hmm;
    cppjieba::MixSegment mix;
    cppjieba::QuerySegment query;
    mutable std::mutex mutex;
    Model(const std::string &dictPath, const std::string &hmmPath)
        : dictionary(dictPath), hmm(hmmPath), mix(&dictionary, &hmm), query(&dictionary, &hmm) {}
};

QString SearchTokenization::mainTerms() const { return terms(main); }
QString SearchTokenization::expandedTerms() const { return terms(expanded); }

QString SearchTokenizer::defaultResourceDir()
{
    return QDir(QCoreApplication::applicationDirPath()).filePath(QStringLiteral("search-dictionary"));
}

SearchTokenizer::SearchTokenizer(QString resourceDir)
{
    if (resourceDir.trimmed().isEmpty()) {
        mError = QStringLiteral("SEARCH_DICTIONARY_DIRECTORY_MISSING");
        return;
    }
    const QDir dir(resourceDir);
    QByteArray dict, hmm;
    if (!verifiedAsset(dir.filePath(QStringLiteral("jieba.dict.utf8")), QByteArray(DictionarySha), dict)) {
        mError = QStringLiteral("SEARCH_DICTIONARY_MISSING_OR_INVALID");
        return;
    }
    if (!verifiedAsset(dir.filePath(QStringLiteral("hmm_model.utf8")), QByteArray(HmmSha), hmm)) {
        mError = QStringLiteral("SEARCH_HMM_MODEL_MISSING_OR_INVALID");
        return;
    }

    // A single immutable model is shared, but every construction validates the
    // requested resources (a bad package cannot silently reuse another model).
    static std::mutex mutex;
    static std::shared_ptr<Model> cached;
    const std::lock_guard<std::mutex> lock(mutex);
    if (cached) { mModel = cached; return; }

    try {
        // Snapshot verified bytes into private temporary files. The library's
        // path-based parser then never reads a half-updated package resource.
        QTemporaryDir staging;
        if (!staging.isValid()) throw std::runtime_error("staging");
        const QString dictionaryPath = staging.filePath("jieba.dict.utf8");
        const QString modelPath = staging.filePath("hmm_model.utf8");
        if (!writeAsset(dictionaryPath, dict) || !writeAsset(modelPath, hmm))
            throw std::runtime_error("write");
        mModel = std::make_shared<Model>(utf8(dictionaryPath), utf8(modelPath));
        cached = mModel;
    } catch (...) {
        mModel.reset();
        mError = QStringLiteral("SEARCH_DICTIONARY_LOAD_FAILED");
    }
}

QString SearchTokenizer::encodeWord(const QString &word)
{
    if (word.isEmpty()) return {};
    const auto normalized = word.normalized(QString::NormalizationForm_C).toCaseFolded()
        .normalized(QString::NormalizationForm_C);
    return QStringLiteral("w") + QString::fromLatin1(normalized.toUtf8().toHex());
}

SearchTokenization SearchTokenizer::tokenize(const QString &text) const
{
    SearchTokenization result;
    if (!mModel || text.isEmpty() || text.size() > std::numeric_limits<int>::max()) return result;

    const std::lock_guard<std::mutex> lock(mModel->mutex);
    const int size = static_cast<int>(text.size());
    for (int i = 0; i < size;) {
        int width = 0;
        const auto first = runeAt(text, i, width);
        if (han(first)) {
            // Map the upstream Unicode scalar indices back to ORIGINAL UTF-16
            // boundaries, including surrogate pairs before/inside the Han run.
            QVector<int> offset;
            int end = i;
            while (end < size) {
                int n = 0;
                if (!han(runeAt(text, end, n))) break;
                offset.append(end);
                end += n;
            }
            offset.append(end);
            const auto run = utf8(text.mid(i, end - i));
            std::vector<cppjieba::Word> words;
            auto consume = [&](const auto &segment, QVector<SearchToken> &into) {
                segment.Cut(run, words);
                for (const auto &word : words) {
                    const auto firstOffset = static_cast<quint64>(word.unicode_offset);
                    const auto lastOffset = firstOffset + word.unicode_length;
                    if (firstOffset >= static_cast<quint64>(offset.size())
                        || lastOffset >= static_cast<quint64>(offset.size())) continue;
                    const int start = offset.at(static_cast<qsizetype>(firstOffset));
                    appendToken(into, text, start,
                                offset.at(static_cast<qsizetype>(lastOffset)) - start);
                }
            };
            consume(mModel->mix, result.main);
            consume(mModel->query, result.expanded);
            i = end;
            continue;
        }

        if (wordRune(first) || ((first == U'.' || first == U'_') && wordAt(text, i + width))) {
            int end = i + width;
            while (end < size) {
                int n = 0;
                const auto cur = runeAt(text, end, n);
                if (wordRune(cur)) { end += n; continue; }
                if (!connector(cur)) break;
                // Allow chained separators inside a technical word (std::vector,
                // https://host, C:\path). At the end only C++/C# symbols stay.
                int after = end + n;
                while (after < size) {
                    int extra = 0;
                    if (!connector(runeAt(text, after, extra))) break;
                    after += extra;
                }
                if (wordAt(text, after)) { end = after; continue; }
                if (cur == U'+' || cur == U'#') { end += n; continue; }
                break;
            }
            appendToken(result.main, text, i, end - i);
            expandTechnical(result.expanded, text, i, end);
            i = end;
        } else {
            i += width;
        }
    }
    result.expanded += result.main;
    std::sort(result.expanded.begin(), result.expanded.end(), [](const SearchToken &a, const SearchToken &b) {
        if (a.start != b.start) return a.start < b.start;
        if (a.length != b.length) return a.length < b.length;
        return a.encoded < b.encoded;
    });
    result.expanded.erase(std::unique(result.expanded.begin(), result.expanded.end(),
        [](const SearchToken &a, const SearchToken &b) {
            return a.start == b.start && a.length == b.length && a.encoded == b.encoded;
        }), result.expanded.end());
    return result;
}
