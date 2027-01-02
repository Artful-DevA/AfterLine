// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
//
// afterline-summarizer: local meeting notes and question answering with a
// GGUF language model (llama.cpp).
//
//   afterline-summarizer --model qwen.gguf --transcript transcript.json
//       --output notes.json [--title "Weekly sync"] [--threads N] [--ctx 8192]
//   afterline-summarizer --model qwen.gguf --ask "What did we decide?"
//       --passages passages.json --output answer.json
//   afterline-summarizer --model qwen.gguf --catchup live-lines.json [--ask "..."]
//       --output catchup.json
//
// Notes are built in sections so meetings of any length fit the model's
// context: each section is turned into structured, cited notes, the results
// are checked against the transcript and merged, and a final short pass
// writes the title and overall summary from the section summaries.
#include "Notes.h"
#include "core/TextCleanup.h"
#include "Protocol.h"

#include <ggml-backend.h>
#include <llama.h>
#include <llama-ext.h>  // memory measurement (llama.cpp's staging API; pinned version)

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QSaveFile>
#include <QDateTime>
#include <QFile>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonDocument>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <numeric>
#include <vector>

using namespace engine;

namespace {

void quietLog(ggml_log_level level, const char *text, void *)
{
    if (level >= GGML_LOG_LEVEL_ERROR)
        std::fputs(text, stderr);
}

class Model {
public:
    ~Model()
    {
        if (m_ctx)
            llama_free(m_ctx);
        if (m_model)
            llama_model_free(m_model);
    }

    // `gpu`: use a graphics card when there is one (not on a Mac, where
    // Metal is always used). As much of the model as fits in the card's free
    // memory goes there; the rest stays with the processor.
    bool load(const QString &path, int ctx, int threads, bool gpu, QString *error)
    {
        m_path = path.toLocal8Bit();
        m_cp = llama_context_default_params();
        m_cp.n_ctx = uint32_t(ctx);
        m_cp.n_batch = 512;
        m_cp.n_threads = threads;
        m_cp.n_threads_batch = threads;
        m_cp.no_perf = true;
        if (gpu) {
            // On the card, the model's working memory (the KV cache) at 8
            // bits instead of 16: half the memory for no noticeable change in
            // the notes, so the whole model fits on 4 GB cards. Needs flash
            // attention; open() falls back to 16 bits. Not on the processor:
            // there it reads the transcript about 3 times slower (measured).
            m_cp.flash_attn_type = LLAMA_FLASH_ATTN_TYPE_ENABLED;
            m_cp.type_k = GGML_TYPE_Q8_0;
            m_cp.type_v = GGML_TYPE_Q8_0;
            const Gpu card = pickGpu();
#ifdef __APPLE__
            // Apple silicon shares its memory with the graphics: the whole
            // model goes there, and the processor takes over if that fails.
            const int layers = card.valid() ? 999 : 0;
#else
            const int layers = card.valid() ? layersThatFit(card) : 0;
#endif
            if (layers > 0) {
                if (layers > m_layers)
                    std::fprintf(stderr, "summarizer: using %s for all layers (%zu MB free)\n",
                                 qPrintable(card.name), card.freeBytes / (1024 * 1024));
                else
                    std::fprintf(stderr, "summarizer: using %s for %d of %d layers (%zu MB free)\n",
                                 qPrintable(card.name), layers, m_layers, card.freeBytes / (1024 * 1024));
                m_devices = {ggml_backend_dev_t(card.device), nullptr};
                llama_model_params mp = llama_model_default_params();
                mp.devices = m_devices.data();
                mp.n_gpu_layers = layers;
                if (!simulateGpuFailure("load") && open(mp, error)) {
                    m_onGpu = true;
                    emitEvent({{"type", "device"}, {"name", card.name}});
                    return true;
                }
                std::fputs("summarizer: the graphics card could not load the model; using the processor\n", stderr);
                close();
            } else if (card.valid()) {
                std::fprintf(stderr, "summarizer: not enough free memory on %s; using the processor\n",
                             qPrintable(card.name));
            } else {
                std::fputs("summarizer: no graphics card found; using the processor\n", stderr);
            }
        }
        return openOnCpu(error);
    }

    // After the graphics card failed partway: the same model on the processor.
    bool fallBackToCpu()
    {
        if (!m_onGpu)
            return false;
        std::fputs("summarizer: the graphics card failed; continuing on the processor\n", stderr);
        close();
        QString error;
        if (!openOnCpu(&error))
            fail(error);
        return true;
    }

    int contextSize() const { return int(llama_n_ctx(m_ctx)); }

    int countTokens(const QString &text) const
    {
        const QByteArray utf8 = text.toUtf8();
        return -llama_tokenize(m_vocab, utf8.constData(), int32_t(utf8.size()), nullptr, 0, false, true);
    }

    // Runs one chat turn constrained by a JSON grammar. Returns the parsed
    // object, or an empty object on failure.
    // `timeLimitSeconds` (0 = none) bounds the writing, not the reading: a
    // step that runs out of time gives up and the caller falls back.
    QJsonObject generate(const QString &system, const QString &user, const QString &grammar, int maxTokens,
                         const std::function<void(double)> &onProgress, QString *error, int timeLimitSeconds = 0,
                         const notes::JsonShape *shape = nullptr)
    {
        m_decodeFailed = false;
        QJsonObject result =
            generateOnce(system, user, grammar, maxTokens, onProgress, error, timeLimitSeconds, shape);
        if (m_decodeFailed && !g_abort && fallBackToCpu()) {
            m_decodeFailed = false;
            result = generateOnce(system, user, grammar, maxTokens, onProgress, error, timeLimitSeconds, shape);
        }
        return result;
    }

    QJsonObject generateOnce(const QString &system, const QString &user, const QString &grammar, int maxTokens,
                             const std::function<void(double)> &onProgress, QString *error, int timeLimitSeconds,
                             const notes::JsonShape *shape)
    {
        const QByteArray sys = system.toUtf8(), usr = user.toUtf8();
        llama_chat_message msgs[2] = {{"system", sys.constData()}, {"user", usr.constData()}};
        std::vector<char> buf(size_t(sys.size() + usr.size()) * 2 + 1024);
        int len = llama_chat_apply_template(m_template.constData(), msgs, 2, true, buf.data(), int(buf.size()));
        if (len > int(buf.size())) {
            buf.resize(size_t(len) + 1);
            len = llama_chat_apply_template(m_template.constData(), msgs, 2, true, buf.data(), int(buf.size()));
        }
        if (len < 0) {
            *error = "The notes model's chat format is not supported.";
            return {};
        }
        std::vector<llama_token> tokens(size_t(len) + 16);
        const int n = llama_tokenize(m_vocab, buf.data(), len, tokens.data(), int32_t(tokens.size()), true, true);
        if (n < 0) {
            *error = "Could not prepare the transcript for the notes model.";
            return {};
        }
        tokens.resize(size_t(n));
        if (n + maxTokens > contextSize()) {
            *error = "A transcript section is too long for the notes model.";
            return {};
        }
        // The start every request shares with the previous one (the
        // instructions, for every part of a meeting) is already in the model's
        // memory: only the rest is read. At least the last token is read
        // again, for the first word of the answer.
        int keep = 0;
        while (keep < int(m_cached.size()) && keep < n - 1 && m_cached[size_t(keep)] == tokens[size_t(keep)])
            ++keep;
        llama_memory_t memory = llama_get_memory(m_ctx);
        if (keep == 0 || !llama_memory_seq_rm(memory, 0, keep, -1)) {
            llama_memory_clear(memory, true);
            keep = 0;
        }
        m_cached.clear();  // until this request has been read
        QElapsedTimer reading;
        reading.start();
        const int batch = int(llama_n_batch(m_ctx));
        for (int i = keep; i < n; i += batch) {
            if (g_abort)
                return {};
            const int k = std::min(batch, n - i);
            if ((m_onGpu && simulateGpuFailure("run")) ||
                llama_decode(m_ctx, llama_batch_get_one(tokens.data() + i, k)) != 0) {
                m_decodeFailed = true;
                *error = "The notes model failed while reading the transcript.";
                return {};
            }
            // Reading the transcript is most of the work; count it as 70%.
            onProgress(0.7 * double(i + k) / n);
        }
        m_cached = tokens;

        // Each word is picked from the 40 likeliest that fit the format, then
        // repetition penalty, temperature and a seeded draw (see pick()).
        const QByteArray g = grammar.toUtf8();
        llama_sampler *gs = llama_sampler_init_grammar(m_vocab, g.constData(), "root");
        if (!gs) {
            *error = "Internal error: invalid output grammar.";
            return {};
        }
        llama_sampler *chain = llama_sampler_chain_init(llama_sampler_chain_default_params());
        llama_sampler_chain_add(chain, llama_sampler_init_penalties(llama_vocab_n_tokens(m_vocab), 256, 1.1f, 0.0f, 0.0f));
        llama_sampler_chain_add(chain, llama_sampler_init_temp(0.2f));
        // The benchmark can vary the draw (AFTERLINE_NOTES_SEED) to see how much
        // results move between runs; the app always uses the same one.
        static const uint32_t seed = uint32_t(qEnvironmentVariableIntValue("AFTERLINE_NOTES_SEED"));
        llama_sampler_chain_add(chain, llama_sampler_init_dist(seed ? seed : 42));

        const double readSeconds = reading.elapsed() / 1000.0;
        QByteArray out;
        QJsonArray pieces;  // for the benchmark trace
        int forcedTokens = 0;
        bool complete = false;
        QElapsedTimer writing;
        writing.start();
        int written = 0;
        bool outOfTime = false;
        for (int i = 0; i < maxTokens; ++i) {
            if (g_abort)
                break;
            if (timeLimitSeconds > 0 && writing.elapsed() > qint64(timeLimitSeconds) * 1000) {
                outOfTime = true;
                break;
            }
            llama_token tok = pick(gs, chain);
            ++written;
            if (llama_vocab_is_eog(m_vocab, tok)) {
                complete = true;
                break;
            }
            char piece[256];
            const int pn = llama_token_to_piece(m_vocab, tok, piece, sizeof(piece), 0, false);
            if (pn > 0)
                out.append(piece, pn);
            if (m_trace)
                pieces.append(QString::fromUtf8(piece, std::max(pn, 0)));
            if (onText)
                onText(out);
            if (llama_decode(m_ctx, llama_batch_get_one(&tok, 1)) != 0) {
                m_decodeFailed = !g_abort;
                break;
            }
            if (i % 16 == 0)
                onProgress(0.7 + 0.3 * double(i) / maxTokens);
            // The grammar ends at the closing brace of the root object.
            QJsonParseError pe;
            if (out.endsWith('}') && QJsonDocument::fromJson(out, &pe).isObject()) {
                complete = true;
                break;
            }
            // What the format forces next (field names, brackets, layout) is
            // read in one go, like the transcript, instead of written word
            // by word: the model gets exactly the words it would have written.
            // One fixed stretch can lead straight into the next (a list's
            // closing bracket, then the next field's name).
            int forced = 0;
            for (int k = 0; shape && k < 3; ++k) {
                const int f = force(notes::forcedContinuation(QString::fromUtf8(out), *shape), gs, chain, &out,
                                    m_trace ? &pieces : nullptr);
                if (f <= 0) {
                    forced = f < 0 ? -1 : forced;
                    break;
                }
                forced += f;
            }
            if (forced < 0) {
                m_decodeFailed = !g_abort;
                break;
            }
            if (forced > 0) {
                forcedTokens += forced;
                i += forced;
                if (onText)
                    onText(out);
                if (out.endsWith('}') && QJsonDocument::fromJson(out, &pe).isObject()) {
                    complete = true;
                    break;
                }
            }
        }
        llama_sampler_free(chain);
        llama_sampler_free(gs);
        // Speed, for problem reports: reading is the transcript, writing the notes.
        const double writeSeconds = writing.elapsed() / 1000.0;
        std::fprintf(stderr,
                     "summarizer: read %d tokens (%d remembered) in %.1f s (%.0f/s), wrote %d in %.1f s (%.1f/s)\n",
                     n - keep, keep, readSeconds, (n - keep) / std::max(readSeconds, 0.001), written, writeSeconds,
                     written / std::max(writeSeconds, 0.001));
        if (m_trace) {
            // bench/notes/run.py: what each step read and wrote, word by word.
            const QJsonObject t{{"read", n - keep}, {"remembered", keep}, {"readSeconds", readSeconds},
                                {"written", written}, {"forced", forcedTokens}, {"writeSeconds", writeSeconds},
                                {"pieces", pieces}};
            m_trace->write(QJsonDocument(t).toJson(QJsonDocument::Compact) + '\n');
            m_trace->flush();
        }
        if (g_abort)
            return {};
        QJsonParseError pe;
        QJsonDocument doc = QJsonDocument::fromJson(out, &pe);
        if (!complete && !m_decodeFailed && (outOfTime || written >= maxTokens)) {
            // Cut off by the length or time limit: keep the items it finished
            // rather than losing the whole answer. (Facts the organising step
            // did not reach are still listed under "Also discussed".)
            doc = QJsonDocument::fromJson(notes::closeTruncatedJson(out), &pe);
            if (doc.isObject()) {
                std::fprintf(stderr, "summarizer: the answer reached its %s limit; keeping the finished items\n",
                             outOfTime ? "time" : "length");
                complete = true;
            }
        }
        if (!complete || !doc.isObject()) {
            *error = outOfTime ? QStringLiteral("The notes model ran out of time.")
                               : QStringLiteral("The notes model gave an incomplete answer.");
            return {};
        }
        return doc.object();
    }

    // Called with the answer so far after every word (Catch me up shows its
    // urgent part before the rest is written).
    std::function<void(const QByteArray &)> onText;

    // Set AFTERLINE_NOTES_TRACE to a file to record every step (benchmarks).
    std::unique_ptr<QFile> m_trace = [] {
        const QString path = qEnvironmentVariable("AFTERLINE_NOTES_TRACE");
        auto f = std::make_unique<QFile>(path);
        return !path.isEmpty() && f->open(QIODevice::Append) ? std::move(f) : nullptr;
    }();

private:
    // The next word: the same choice as filtering the whole vocabulary by the
    // grammar and keeping the 40 likeliest, but the grammar is only checked
    // on the likeliest words until 40 fit (checking all 150,000 took a few
    // percent of the writing time).
    // Feeds `text` to the model as if it had written it, as far as the
    // grammar allows, in one batch. Returns the number of words fed, or -1
    // if the model failed.
    int force(const QString &text, llama_sampler *grammar, llama_sampler *rest, QByteArray *out, QJsonArray *trace)
    {
        if (text.isEmpty())
            return 0;
        const QByteArray utf8 = text.toUtf8();
        std::vector<llama_token> toks(size_t(utf8.size()) + 8);
        const int n = llama_tokenize(m_vocab, utf8.constData(), int(utf8.size()), toks.data(), int(toks.size()), false,
                                     false);
        if (n <= 0)
            return 0;
        toks.resize(size_t(n));
        std::vector<llama_token> fed;
        for (const llama_token tok : toks) {
            llama_token_data d{tok, 0.0f, 0.0f};
            llama_token_data_array a{&d, 1, -1, false};
            llama_sampler_apply(grammar, &a);
            if (d.logit == -INFINITY)
                break;  // the layout differs from what the grammar allows here: the model goes on
            // The random draw the model would have made for this word, so the
            // words after it are drawn exactly as without forcing.
            llama_token_data only{tok, 0.0f, 0.0f};
            llama_token_data_array one{&only, 1, -1, false};
            llama_sampler_apply(rest, &one);
            llama_sampler_accept(grammar, tok);
            llama_sampler_accept(rest, tok);
            char piece[256];
            const int pn = llama_token_to_piece(m_vocab, tok, piece, sizeof(piece), 0, false);
            if (pn > 0)
                out->append(piece, pn);
            if (trace)
                trace->append(QJsonObject{{"forced", QString::fromUtf8(piece, std::max(pn, 0))}});
            fed.push_back(tok);
        }
        if (fed.empty())
            return 0;
        if (llama_decode(m_ctx, llama_batch_get_one(fed.data(), int32_t(fed.size()))) != 0)
            return -1;
        return int(fed.size());
    }

    llama_token pick(llama_sampler *grammar, llama_sampler *rest)
    {
        constexpr size_t kTopK = 40;
        const float *logits = llama_get_logits_ith(m_ctx, -1);
        const int vocab = llama_vocab_n_tokens(m_vocab);
        m_order.resize(size_t(vocab));
        std::iota(m_order.begin(), m_order.end(), 0);
        auto likelier = [logits](llama_token a, llama_token b) {
            return logits[a] > logits[b] || (logits[a] == logits[b] && a < b);
        };
        m_top.clear();
        std::vector<llama_token_data> block;
        auto keepFitting = [&](auto first, auto last) {
            block.clear();
            for (auto it = first; it != last; ++it)
                block.push_back({*it, logits[*it], 0.0f});
            llama_token_data_array a{block.data(), block.size(), -1, false};
            llama_sampler_apply(grammar, &a);
            for (const auto &d : block) {
                if (d.logit != -INFINITY)
                    m_top.push_back(d);
            }
        };
        // Usually plenty of the 256 likeliest words fit.
        const auto likeliest = m_order.begin() + std::min(vocab, 256);
        std::partial_sort(m_order.begin(), likeliest, m_order.end(), likelier);
        keepFitting(m_order.begin(), likeliest);
        if (m_top.size() < kTopK && likeliest != m_order.end()) {
            // Few words fit here (a reference, a bracket): check all the
            // others in one pass, then keep the likeliest of those.
            const size_t sorted = m_top.size();
            keepFitting(likeliest, m_order.end());
            const auto from = m_top.begin() + std::ptrdiff_t(sorted);
            const auto upTo = from + std::ptrdiff_t(std::min(kTopK - sorted, size_t(m_top.end() - from)));
            std::partial_sort(from, upTo, m_top.end(), [&](const llama_token_data &x, const llama_token_data &y) {
                return likelier(x.id, y.id);
            });
        }
        if (m_top.size() > kTopK)
            m_top.resize(kTopK);
        if (m_top.empty())  // nothing fits: end the answer (it is then incomplete)
            return llama_vocab_eos(m_vocab);
        llama_token_data_array a{m_top.data(), m_top.size(), -1, true};
        llama_sampler_apply(rest, &a);
        const llama_token tok = m_top[size_t(a.selected)].id;
        llama_sampler_accept(grammar, tok);
        llama_sampler_accept(rest, tok);
        return tok;
    }

    bool open(const llama_model_params &mp, QString *error)
    {
        m_model = llama_model_load_from_file(m_path.constData(), mp);
        if (!m_model) {
            *error = "The notes model could not be loaded. It may be damaged: remove it in Settings → AI "
                     "models and download it again.";
            return false;
        }
        m_vocab = llama_model_get_vocab(m_model);
        m_ctx = llama_init_from_model(m_model, m_cp);
        if (!m_ctx && m_cp.type_v != GGML_TYPE_F16) {
            std::fputs("summarizer: no 8-bit working memory here; using 16 bits\n", stderr);
            m_cp.type_k = m_cp.type_v = GGML_TYPE_F16;
            m_cp.flash_attn_type = LLAMA_FLASH_ATTN_TYPE_AUTO;
            m_ctx = llama_init_from_model(m_model, m_cp);
        }
        if (!m_ctx) {
            *error = "Not enough memory for the notes model. Close other applications or choose the "
                     "smaller notes model in Settings → AI models.";
            return false;
        }
        const char *tmpl = llama_model_chat_template(m_model, nullptr);
        m_template = tmpl ? tmpl : "chatml";
        return true;
    }

    bool openOnCpu(QString *error)
    {
        m_onGpu = false;
        const llama_context_params defaults = llama_context_default_params();
        m_cp.flash_attn_type = defaults.flash_attn_type;
        m_cp.type_k = defaults.type_k;
        m_cp.type_v = defaults.type_v;
        m_devices = {nullptr};  // no devices: the processor only
        llama_model_params mp = llama_model_default_params();
        mp.devices = m_devices.data();
        mp.n_gpu_layers = 0;
        if (open(mp, error)) {
            emitEvent({{"type", "device"}, {"name", QString()}});
            return true;
        }
        return false;
    }

    void close()
    {
        m_cached.clear();
        if (m_ctx)
            llama_free(m_ctx);
        if (m_model)
            llama_model_free(m_model);
        m_ctx = nullptr;
        m_model = nullptr;
    }

    // Graphics memory the model and its context would take with `layers`
    // layers on the card, measured by llama.cpp without allocating anything.
    // Also learns the number of layers. Returns 0 if it cannot be measured.
    size_t needs(const Gpu &card, int layers)
    {
        std::vector<ggml_backend_dev_t> devices{ggml_backend_dev_t(card.device), nullptr};
        llama_model_params mp = llama_model_default_params();
        mp.devices = devices.data();
        mp.n_gpu_layers = layers;
        mp.no_alloc = true;
        mp.load_mode = LLAMA_LOAD_MODE_NONE;
        llama_model *model = llama_model_load_from_file(m_path.constData(), mp);
        if (!model)
            return 0;
        m_layers = llama_model_n_layer(model);
        size_t bytes = 0;
        if (llama_context *ctx = llama_init_from_model(model, m_cp)) {
            for (const auto &[buft, mb] : llama_get_memory_breakdown(ctx))
                if (!ggml_backend_buft_is_host(buft) && ggml_backend_buft_get_device(buft) == card.device)
                    bytes += mb.total();
            llama_free(ctx);
        }
        llama_model_free(model);
        return bytes;
    }

    // As many layers as fit in the card's free memory, keeping a margin for
    // the desktop, the browser and the call. 0: use the processor.
    int layersThatFit(const Gpu &card)
    {
        // The free memory is measured after the desktop, the browser and the
        // call app took theirs; this is room for them to grow.
        constexpr size_t kMargin = 400ull * 1024 * 1024;
        if (card.freeBytes <= kMargin)
            return 0;
        const size_t room = card.freeBytes - kMargin;
        const size_t full = needs(card, -1);
        if (full == 0 || m_layers <= 0)
            return 0;
        if (full <= room)
            return m_layers + 1;  // every layer, and the output layer
        // Partly on the card: estimate from the cost of one layer, then
        // check, stepping down until it fits.
        const size_t base = needs(card, 0);
        const double perLayer = double(full > base ? full - base : full) / (m_layers + 1);
        int layers = int(std::min<double>(m_layers, double(room > base ? room - base : 0) / perLayer));
        while (layers >= m_layers / 4) {
            const size_t bytes = needs(card, layers);
            if (bytes > 0 && bytes <= room)
                return layers;
            layers -= std::max(1, m_layers / 12);
        }
        return 0;  // a sliver of the model on the card is not worth the copying
    }

    QByteArray m_path;
    llama_context_params m_cp{};
    std::vector<ggml_backend_dev_t> m_devices;
    int m_layers = 0;
    bool m_onGpu = false;
    bool m_decodeFailed = false;

    llama_model *m_model = nullptr;
    llama_context *m_ctx = nullptr;
    const llama_vocab *m_vocab = nullptr;
    QByteArray m_template;
    std::vector<llama_token> m_cached;
    std::vector<llama_token> m_order;
    std::vector<llama_token_data> m_top;  // the last request's tokens, in the model's memory
};

void usage()
{
    std::fputs("usage: afterline-summarizer --model FILE --transcript FILE --output FILE [--title T] [--names \"A, B\"]\n"
               "       afterline-summarizer --model FILE --ask QUESTION --passages FILE --output FILE\n"
               "       afterline-summarizer --model FILE --classify NOTES --folders FILE [--title T] --output FILE\n"
               "       afterline-summarizer --model FILE --catchup LINES [--ask QUESTION] --output FILE\n"
               "       [--threads N] [--ctx TOKENS] [--language CODE] [--gpu] [--cpu]\n", stderr);
}

QJsonObject readJson(const QString &path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        fail("Cannot read " + path);
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (!doc.isObject() && !doc.isArray())
        fail("Damaged file: " + path);
    return doc.isObject() ? doc.object() : QJsonObject{{"items", doc.array()}};
}

int runAsk(Model &model, const QString &question, const QString &passagesPath, const QString &output)
{
    const QJsonArray passages = readJson(passagesPath)["items"].toArray();
    QString error;
    QJsonObject answer;
    if (passages.isEmpty()) {
        answer = {{"found", false}, {"answer", "There is nothing in your meetings about this yet."},
                  {"sources", QJsonArray()}};
    } else {
        const QJsonObject raw = model.generate(notes::askSystemPrompt(), notes::askUserPrompt(question, passages),
                                               notes::askGrammar(), 600,
                                               [](double f) { progress(f, "Thinking"); }, &error);
        if (g_abort) {
            emitEvent({{"type", "cancelled"}});
            return 3;
        }
        if (raw.isEmpty())
            fail(error);
        answer = notes::validateAnswer(raw, int(passages.size()));
    }
    answer["question"] = question;
    if (!writeJsonFile(output, answer, &error))
        fail("Could not save the answer: " + error);
    emitEvent({{"type", "done"}});
    return 0;
}

// Catch me up: the last few minutes of a live meeting, or (with a question)
// an answer from the live transcript so far.
int runCatchUp(Model &model, const QString &question, const QString &linesPath, const QString &output)
{
    const QJsonArray lines = readJson(linesPath)["items"].toArray();
    QString error;
    QJsonObject result;
    if (question.isEmpty()) {
        // Whether the user was just asked something is written first and sent
        // as soon as it is complete; what is going on follows.
        bool urgentSent = false;
        model.onText = [&](const QByteArray &soFar) {
            if (urgentSent)
                return;
            const QJsonObject urgent = notes::catchUpUrgentSoFar(soFar, lines);
            if (urgent.isEmpty())
                return;
            urgentSent = true;
            QJsonObject event = urgent;
            event["type"] = "urgent";
            emitEvent(event);
        };
        const QJsonObject raw = model.generate(notes::catchUpSystemPrompt(), notes::catchUpUserPrompt(lines),
                                               notes::catchUpGrammar(), 300,
                                               [](double f) { progress(f, "Catching up"); }, &error);
        model.onText = nullptr;
        if (g_abort) {
            emitEvent({{"type", "cancelled"}});
            return 3;
        }
        if (raw.isEmpty())
            fail(error);
        result = notes::validateCatchUp(raw, lines);
    } else {
        const QJsonObject raw = model.generate(notes::liveAskSystemPrompt(),
                                               notes::liveAskUserPrompt(question, lines), notes::askGrammar(), 400,
                                               [](double f) { progress(f, "Thinking"); }, &error);
        if (g_abort) {
            emitEvent({{"type", "cancelled"}});
            return 3;
        }
        if (raw.isEmpty())
            fail(error);
        result = notes::validateAnswer(raw, int(lines.size()));
        if (!result["found"].toBool() && result["answer"].toString().isEmpty())
            result["answer"] = QStringLiteral("That hasn't come up in the meeting so far.");
        result["question"] = question;
    }
    if (!writeJsonFile(output, result, &error))
        fail("Could not save the answer: " + error);
    emitEvent({{"type", "done"}});
    return 0;
}

int runClassify(Model &model, const QString &notesPath, const QString &foldersPath, const QString &title,
                const QString &output)
{
    const QJsonObject notes = readJson(notesPath);
    QStringList folders;
    for (const auto v : readJson(foldersPath)["items"].toArray())
        folders << v.toString();
    QString error;
    const QJsonObject raw = model.generate(notes::classifySystemPrompt(),
                                           notes::classifyUserPrompt(notes, title, folders),
                                           notes::classifyGrammar(folders), 120,
                                           [](double f) { progress(f, "Choosing a folder"); }, &error);
    if (g_abort) {
        emitEvent({{"type", "cancelled"}});
        return 3;
    }
    if (raw.isEmpty())
        fail(error);
    const QJsonObject result = notes::validateClassification(raw, folders);
    if (!writeJsonFile(output, result, &error))
        fail("Could not save the result: " + error);
    emitEvent({{"type", "done"}});
    return 0;
}

}  // namespace

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    installSignalHandlers();
    lowerPriority();

    QString modelPath, transcriptPath, output, title, question, passagesPath, language, classifyNotes, foldersPath;
    QString catchUpPath;  // live transcript lines for Catch me up
    QString names;  // names and terms spelled the person's way
    int threads = defaultThreads(), ctx = 8192;
    bool gpu = false, cpu = false;
    const QStringList args = app.arguments();
    for (int i = 1; i < args.size(); ++i) {
        const QString a = args[i];
        auto next = [&]() -> QString {
            if (i + 1 >= args.size()) {
                usage();
                std::exit(2);
            }
            return args[++i];
        };
        if (a == "--model") modelPath = next();
        else if (a == "--transcript") transcriptPath = next();
        else if (a == "--output") output = next();
        else if (a == "--title") title = next();
        else if (a == "--names") names = next().simplified();
        else if (a == "--ask") question = next();
        else if (a == "--passages") passagesPath = next();
        else if (a == "--classify") classifyNotes = next();
        else if (a == "--folders") foldersPath = next();
        else if (a == "--language") language = next();
        else if (a == "--threads") threads = std::max(1, next().toInt());
        else if (a == "--ctx") ctx = std::max(2048, next().toInt());
        else if (a == "--gpu") gpu = true;
        else if (a == "--cpu") cpu = true;  // never the graphics card (Macs included)
        else if (a == "--catchup") catchUpPath = next();
        else if (a == "--version") {
            std::printf("afterline-summarizer %s\n", AFTERLINE_VERSION);
            return 0;
        } else if (a == "--stdin-control") {
            // handled by installSignalHandlers()
        } else { usage(); return 2; }
    }
    const bool catchUp = !catchUpPath.isEmpty();
    const bool ask = !question.isEmpty() && !catchUp;
    const bool classify = !classifyNotes.isEmpty();
    if (modelPath.isEmpty() || output.isEmpty() ||
        (!catchUp && (classify ? foldersPath.isEmpty() : ask ? passagesPath.isEmpty() : transcriptPath.isEmpty()))) {
        usage();
        return 2;
    }

    llama_log_set(quietLog, nullptr);
    ggml_backend_load_all_from_path(executableDir().toLocal8Bit().constData());
    llama_backend_init();
    progress(0, "Loading the notes model");
    Model model;
    QString error;
#ifdef __APPLE__
    gpu = true;  // Metal on every Mac AfterLine runs on
#endif
    if (!model.load(modelPath, ctx, threads, gpu && !cpu, &error))
        fail(error);

    if (catchUp)
        return runCatchUp(model, question, catchUpPath, output);
    if (ask)
        return runAsk(model, question, passagesPath, output);
    if (classify)
        return runClassify(model, classifyNotes, foldersPath, title, output);

    const QJsonObject transcript = readJson(transcriptPath);
    std::vector<notes::Line> lines = notes::loadTranscript(transcript);
    // Names spelled the person's way before the model reads them.
    const QStringList nameList = names.split(',', Qt::SkipEmptyParts);
    for (auto &l : lines)
        l.text = afterline::applySpellings(l.text, nameList);
    if (language.isEmpty())
        language = transcript["language"].toString("en");
    if (lines.empty())
        fail("The transcript is empty, so there is nothing to write notes about.");

    // Speech recognition misspells names it has not heard before; the
    // person's list gives the right spelling.
    const QString spelling =
        names.isEmpty() ? QString()
                        : "\n- Correct spellings of names and terms: " + names +
                              ". When the transcript has something that sounds like one of these, write it this way.";
    // Room for the instructions and the answer; the rest is transcript.
    // A meeting in several parts keeps room in each for what the parts
    // before it established.
    const auto countTokens = [&](const QString &t) { return model.countTokens(t); };
    const int kEarlierBudget = 600;
    const int budget = model.contextSize() - 2600;
    auto sections = notes::chunk(lines, countTokens, budget);
    if (sections.size() > 1)
        sections = notes::chunk(lines, countTokens, budget - kEarlierBudget);
    const int parts = int(sections.size());
    const int steps = parts + (parts > 0 ? 1 : 0);

    // Experiment (bench/notes): the format's fixed parts written by the program.
    const bool skeleton = qEnvironmentVariable("AFTERLINE_NOTES_EXPERIMENT").split(',').contains("skeleton");
    const notes::JsonShape extractionShape = notes::extractionShape(), synthesisShape = notes::synthesisShape();
    std::vector<QJsonObject> cleaned;
    notes::Stats stats;

    // Saved progress: after every part, what it gave, in OUTPUT.partial. A run
    // that was stopped (the app closed, the computer shut down) picks up after
    // the last finished part, as long as it would have read the same thing the
    // same way; anything else changed starts afresh.
    const QString partialPath = output + ".partial";
    QCryptographicHash key(QCryptographicHash::Sha256);
    key.addData(QString("1|%1|%2|%3|%4|%5|%6|%7|%8")
                    .arg(QFileInfo(modelPath).fileName())
                    .arg(QFileInfo(modelPath).size())
                    .arg(model.contextSize())
                    .arg(title, language, names, qEnvironmentVariable("AFTERLINE_NOTES_EXPERIMENT"))
                    .arg(qEnvironmentVariable("AFTERLINE_NOTES_SEED"))
                    .toUtf8());
    for (const auto &section : sections) {
        key.addData(QByteArrayLiteral("\x1e"));
        for (const auto &l : section)
            key.addData(QString("%1|%2|%3|%4\n").arg(l.id).arg(l.start).arg(l.source, l.text).toUtf8());
    }
    const QString inputKey = QString::fromLatin1(key.result().toHex());
    int firstPart = 0;
    {
        QFile f(partialPath);
        const QJsonObject saved = f.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(f.readAll()).object()
                                                              : QJsonObject();
        if (saved["key"].toString() == inputKey) {
            firstPart = std::clamp(saved["done"].toInt(), 0, parts);
            for (const auto v : saved["sections"].toArray())
                cleaned.push_back(v.toObject());
            const QJsonObject st = saved["stats"].toObject();
            stats.dropped = st["dropped"].toInt();
            stats.ownersCleared = st["ownersCleared"].toInt();
            stats.datesCleared = st["datesCleared"].toInt();
            stats.notFollowUps = st["notFollowUps"].toInt();
            if (firstPart > 0)
                std::fprintf(stderr, "notes: resuming after part %d of %d\n", firstPart, parts);
        }
    }
    const auto saveProgress = [&](int done) {
        QJsonArray saved;
        for (const auto &c : cleaned)
            saved.append(c);
        QSaveFile f(partialPath);
        if (!f.open(QIODevice::WriteOnly))
            return;
        f.write(QJsonDocument(QJsonObject{{"key", inputKey},
                                          {"done", done},
                                          {"sections", saved},
                                          {"stats", QJsonObject{{"dropped", stats.dropped},
                                                                {"ownersCleared", stats.ownersCleared},
                                                                {"datesCleared", stats.datesCleared},
                                                                {"notFollowUps", stats.notFollowUps}}}})
                    .toJson(QJsonDocument::Compact));
        f.commit();
    };

    for (int i = firstPart; i < parts; ++i) {
        const QString stage = parts > 1 ? QString("Writing notes (part %1 of %2)").arg(i + 1).arg(parts)
                                        : QStringLiteral("Writing notes");
        const bool local = notes::localLineNumbers();
        const auto &section = sections[size_t(i)];
        QJsonObject raw = model.generate(
            notes::extractionSystemPrompt(language) + spelling,
            notes::extractionUserPrompt(title, i + 1, parts, local ? notes::numberedFromZero(section) : section,
                                        notes::earlierInMeeting(cleaned, countTokens, kEarlierBudget)),
            notes::extractionGrammar(), 1800, [&](double f) { progress((i + f) / steps, stage); }, &error, 0,
            skeleton ? &extractionShape : nullptr);
        if (g_abort) {
            emitEvent({{"type", "cancelled"}});
            return 3;
        }
        if (raw.isEmpty()) {
            // One bad section should not cost the whole meeting its notes.
            std::fprintf(stderr, "section %d: %s\n", i + 1, qPrintable(error));
            stats.dropped++;
            saveProgress(i + 1);
            continue;
        }
        if (local)
            raw = notes::withSectionLineNumbers(raw, section);
        cleaned.push_back(notes::validateSection(raw, section, lines, &stats));
        saveProgress(i + 1);
    }
    if (cleaned.empty())
        fail(error.isEmpty() ? QStringLiteral("No notes could be generated.") : error);

    QJsonObject merged = notes::mergeSections(cleaned);
    notes::attachTimes(merged, lines);
    QStringList summaries, points;
    for (const auto v : merged["section_summaries"].toArray())
        summaries << v.toString();
    for (const auto v : merged["key_points"].toArray())
        if (points.size() < 12)
            points << v.toObject()["text"].toString();

    // Synthesis: what was worth remembering, organised by theme, built only
    // from the facts above (so every point keeps its citations).
    QHash<QString, QJsonObject> refs;
    const QString synthPrompt = notes::synthesisUserPrompt(title, merged, &refs);
    const QString synthSystem = notes::synthesisSystemPrompt(language) + spelling;
    const int promptTokens = model.countTokens(synthSystem + synthPrompt) + 64;
    const int room = model.contextSize() - promptTokens;
    QJsonObject synthesis;
    if (room >= 900) {
        // Bounded in length and time: if the model has not finished
        // organising after a few minutes, the simpler overview is used.
        const QJsonObject raw = model.generate(synthSystem, synthPrompt, notes::synthesisGrammar(refs.keys()),
                                               std::min(2400, room - 32),
                                               [&](double f) { progress((parts + f) / steps, "Organising the notes"); },
                                               &error, 300, skeleton ? &synthesisShape : nullptr);
        if (g_abort) {
            emitEvent({{"type", "cancelled"}});
            return 3;
        }
        if (!raw.isEmpty())
            synthesis = notes::validateSynthesis(raw, refs);
        else
            std::fprintf(stderr, "synthesis: %s\n", qPrintable(error));
    } else {
        std::fprintf(stderr, "synthesis skipped: %d facts do not fit the context\n", int(refs.size()));
    }
    const bool synthesised = !synthesis["themes"].toArray().isEmpty() && !synthesis["essentials"].toArray().isEmpty();
    if (synthesised) {
        for (const char *key : {"who", "meeting_type", "gist", "essentials", "themes"})
            merged[key] = synthesis[key];
        merged["title"] = synthesis["title"].toString();
        merged["summary"] = synthesis["gist"].toString();
    } else {
        // The previous, simpler overview: a title and a few sentences.
        const QJsonObject overview = model.generate(
            notes::overviewSystemPrompt(language) + spelling, notes::overviewUserPrompt(title, summaries, points),
            notes::overviewGrammar(), 400, [&](double f) { progress((parts + f) / steps, "Summarising"); }, &error);
        if (g_abort) {
            emitEvent({{"type", "cancelled"}});
            return 3;
        }
        merged["title"] = overview["title"].toString().trimmed();
        merged["summary"] = overview["summary"].toString().trimmed();
    }
    if (merged["summary"].toString().isEmpty())
        merged["summary"] = summaries.join(' ');
    // Numbers people said that the notes do not mention: kept, with where.
    const QJsonArray figures = notes::uncoveredFigures(lines, merged);
    if (!figures.isEmpty()) {
        QJsonArray points = merged["key_points"].toArray();
        for (const auto f : figures)
            points.append(f);
        merged["key_points"] = points;
        if (synthesised) {
            QJsonArray themes = merged["themes"].toArray();
            themes.append(QJsonObject{{"heading", QString()}, {"figures", true}, {"points", figures}});
            merged["themes"] = themes;
        }
    }
    // Detailed notes keep each part's summary with where it starts.
    QJsonArray partList;
    for (int i = 0; i < summaries.size() && i < parts; ++i)
        partList.append(QJsonObject{{"summary", summaries[i]}, {"start", sections[size_t(i)].front().start}});
    merged["parts"] = partList;
    merged.remove("section_summaries");
    merged["version"] = synthesised ? 2 : 1;
    merged["model"] = QFileInfo(modelPath).completeBaseName();
    merged["language"] = language;
    merged["created"] = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    merged["sections"] = parts;
    merged["checks"] = QJsonObject{{"unsupportedItemsRemoved", stats.dropped},
                                   {"ownersCleared", stats.ownersCleared}, {"notFollowUps", stats.notFollowUps},
                                   {"deadlinesCleared", stats.datesCleared},
                                   {"synthesised", synthesised}, {"pointsNotThemed", synthesis["uncited_points"].toInt()}};
    // And in what the model wrote.
    if (!nameList.isEmpty()) {
        std::function<QJsonValue(const QJsonValue &)> fix = [&](const QJsonValue &v) -> QJsonValue {
            if (v.isString())
                return afterline::applySpellings(v.toString(), nameList);
            if (v.isArray()) {
                QJsonArray a;
                for (const auto x : v.toArray())
                    a.append(fix(x));
                return a;
            }
            if (v.isObject()) {
                QJsonObject o = v.toObject();
                for (auto it = o.begin(); it != o.end(); ++it)
                    it.value() = fix(it.value());
                return o;
            }
            return v;
        };
        for (const char *key : {"gist", "summary", "title", "who", "essentials", "themes", "key_points", "decisions",
                                "action_items", "open_questions", "dates", "parts"})
            if (merged.contains(key))
                merged[key] = fix(merged[key]);
    }
    if (!writeJsonFile(output, merged, &error))
        fail("Could not save the notes: " + error);
    QFile::remove(partialPath);
    emitEvent({{"type", "done"}});
    return 0;
}
