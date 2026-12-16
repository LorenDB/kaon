#include "LaunchOptions.h"

#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <iterator>
#include <optional>

namespace
{
    const auto command = "%command%"_L1;
    const auto dllOverrides = "WINEDLLOVERRIDES"_L1;

    // Splits on whitespace outside quotes. The quotes and backslash escapes stay in the tokens.
    QStringList tokens(const QString &text)
    {
        QStringList out;
        QString current;
        QChar quote;
        for (qsizetype i = 0; i < text.size(); ++i)
        {
            const auto c = text.at(i);
            if (!quote.isNull())
            {
                current += c;
                if (quote == u'"' && c == u'\\' && i + 1 < text.size())
                    current += text.at(++i);
                else if (c == quote)
                    quote = QChar{};
            }
            else if (c == u'\\' && i + 1 < text.size())
            {
                current += c;
                current += text.at(++i);
            }
            else if (c == u'"' || c == u'\'')
            {
                quote = c;
                current += c;
            }
            else if (c.isSpace())
            {
                if (!current.isEmpty())
                    out << current;
                current.clear();
            }
            else
                current += c;
        }
        if (!current.isEmpty())
            out << current;
        return out;
    }

    QString unquoted(const QString &value)
    {
        if (value.size() < 2 || !value.endsWith(value.at(0)))
            return value;
        if (value.startsWith(u'\''))
            return value.mid(1, value.size() - 2);
        if (!value.startsWith(u'"'))
            return value;
        QString out;
        out.reserve(value.size() - 2);
        for (qsizetype i = 1; i + 1 < value.size(); ++i)
        {
            const auto c = value.at(i);
            if (c == u'\\' && i + 2 < value.size())
            {
                const auto next = value.at(i + 1);
                if (next == u'\\' || next == u'"' || next == u'$' || next == u'`')
                {
                    out += next;
                    ++i;
                    continue;
                }
            }
            out += c;
        }
        return out;
    }

    // WINEDLLOVERRIDES is always written with quotes, the way every guide shows it. Anything else gets them only when
    // the shell would need them.
    QString assignment(const QString &name, const QString &value)
    {
        static const QRegularExpression plain{R"(^[A-Za-z0-9_./:,+@%=-]*$)"_L1};
        if (name != dllOverrides && plain.match(value).hasMatch())
            return name + '='_L1 + value;
        QString escaped;
        escaped.reserve(value.size());
        for (const auto c : value)
        {
            if (c == u'\\' || c == u'"' || c == u'$' || c == u'`')
                escaped += u'\\';
            escaped += c;
        }
        return name + "=\""_L1 + escaped + '"'_L1;
    }

    // Whether the shell would expand anything in a word the player wrote: $ or a backtick outside single quotes, or a
    // ~ where an assignment takes it for the home folder. Kaon keeps such words exactly as they are.
    bool expands(const QString &word)
    {
        QChar quote;
        for (qsizetype i = 0; i < word.size(); ++i)
        {
            const auto c = word.at(i);
            if (quote == u'\'')
            {
                if (c == quote)
                    quote = QChar{};
                continue;
            }
            if (c == u'\\')
                ++i;
            else if (c == u'$' || c == u'`')
                return true;
            else if (c == u'"')
                quote = quote.isNull() ? c : QChar{};
            else if (c == u'\'' && quote.isNull())
                quote = c;
            else if (c == u'~' && quote.isNull() && (i == 0 || word.at(i - 1) == u':'))
                return true;
        }
        return false;
    }

    // Whether a word ends by closing a double-quoted stretch, as in X="a b"
    bool endsInDoubleQuotes(const QString &word)
    {
        QChar quote;
        bool closed = false;
        for (qsizetype i = 0; i < word.size(); ++i)
        {
            const auto c = word.at(i);
            closed = false;
            if (!quote.isNull())
            {
                if (quote == u'"' && c == u'\\')
                    ++i;
                else if (c == quote)
                {
                    closed = quote == u'"';
                    quote = QChar{};
                }
            }
            else if (c == u'\\')
                ++i;
            else if (c == u'"' || c == u'\'')
                quote = c;
        }
        return closed;
    }

    // "-1" and "+0.5" are values, not flags: "+fps_max -1" is one setting
    bool isNumber(const QString &token)
    {
        static const QRegularExpression number{R"(^[+-]?(\d+\.?\d*|\.\d+)$)"_L1};
        return number.match(token).hasMatch();
    }

    bool isFlag(const QString &token)
    {
        return (token.startsWith(u'-') || token.startsWith(u'+')) && !isNumber(token);
    }

    // "-width" for the unit "-width 1280"
    QString flagOf(const QString &unit)
    {
        return unit.section(u' ', 0, 0);
    }

    // An argument together with the values that follow it: "-width 1280" and "+mat_vsync 0" each stay in one piece
    QStringList units(const QStringList &arguments)
    {
        QStringList out;
        for (const auto &argument : arguments)
        {
            if (!isFlag(argument) && !out.isEmpty() && isFlag(out.constLast()))
                out.last() += ' '_L1 + argument;
            else
                out << argument;
        }
        return out;
    }

    // "a,b=n,b;c=d" as a list of (mode, DLLs). DLLs that share a mode stay in one clause.
    using Overrides = QList<QPair<QString, QStringList>>;

    // Wine strips a trailing ".dll" when matching WINEDLLOVERRIDES names
    QString canonicalDllName(QString dll)
    {
        dll = dll.trimmed();
        if (dll.size() > 4 && dll.endsWith(".dll"_L1, Qt::CaseInsensitive))
            dll.chop(4);
        return dll;
    }

    // Wine lets the last mention of a DLL decide, so a DLL that turns up again moves to its new mode
    void absorbOverrides(Overrides &modes, const QString &spec)
    {
        for (const auto &clause : spec.split(u';', Qt::SkipEmptyParts))
        {
            const auto eq = clause.indexOf(u'=');
            if (eq < 0)
                continue;
            const auto mode = clause.mid(eq + 1).trimmed();
            for (auto dll : clause.left(eq).split(u',', Qt::SkipEmptyParts))
            {
                dll = canonicalDllName(dll);
                if (dll.isEmpty())
                    continue;
                for (auto &other : modes)
                    if (other.first != mode)
                        other.second.removeIf(
                            [&dll](const QString &listed) { return listed.compare(dll, Qt::CaseInsensitive) == 0; });

                auto it = std::find_if(modes.begin(), modes.end(), [&](const auto &entry) { return entry.first == mode; });
                if (it == modes.end())
                {
                    modes.push_back({mode, {}});
                    it = std::prev(modes.end());
                }
                if (!it->second.contains(dll, Qt::CaseInsensitive))
                    it->second << dll;
            }
        }
    }

    QString mergeOverrides(const QString &a, const QString &b)
    {
        Overrides modes;
        absorbOverrides(modes, a);
        absorbOverrides(modes, b);
        QStringList clauses;
        for (const auto &mode : std::as_const(modes))
            if (!mode.second.isEmpty())
                clauses << mode.second.join(u',') + u'=' + mode.first;
        return clauses.join(u';');
    }

    // Whether every DLL in want is loaded the same way first in have. "native,builtin" and "n,b" are the same thing,
    // and an empty mode ("dxgi=") disables the DLL.
    bool overridesCover(const QString &have, const QString &want)
    {
        Overrides haveModes, wantModes;
        absorbOverrides(haveModes, have);
        absorbOverrides(wantModes, want);
        for (const auto &wanted : std::as_const(wantModes))
        {
            for (const auto &dll : wanted.second)
            {
                const auto match = std::find_if(haveModes.cbegin(), haveModes.cend(), [&](const auto &entry) {
                    return entry.second.contains(dll, Qt::CaseInsensitive);
                });
                if (match == haveModes.cend())
                    return false;
                if (wanted.first.isEmpty())
                {
                    if (!match->first.isEmpty())
                        return false;
                }
                else if (match->first.isEmpty() || match->first.at(0).toLower() != wanted.first.at(0).toLower())
                    return false;
            }
        }
        return true;
    }

    QString compose(const QStringList &envNames,
                    const QHash<QString, QString> &env,
                    const QString &wrapper,
                    const QStringList &argumentUnits)
    {
        QStringList bits;
        for (const auto &name : envNames)
            bits << assignment(name, env.value(name));
        if (!wrapper.isEmpty())
            bits << wrapper;

        const auto arguments = argumentUnits.join(u' ');
        // Steam appends options without %command% to the game's own command line
        if (bits.isEmpty())
            return arguments;
        bits << command;
        if (!arguments.isEmpty())
            bits << arguments;
        return bits.join(u' ');
    }

    bool containsSequence(const QStringList &haystack, const QStringList &needle)
    {
        if (needle.isEmpty())
            return true;
        for (qsizetype i = 0; i + needle.size() <= haystack.size(); ++i)
        {
            bool same = true;
            for (qsizetype j = 0; same && j < needle.size(); ++j)
                same = haystack.at(i + j).compare(needle.at(j), Qt::CaseInsensitive) == 0;
            if (same)
                return true;
        }
        return false;
    }

    // NAME=value as (NAME, value as written). Empty for a word that isn't an assignment.
    std::optional<std::pair<QString, QString>> assignmentIn(const QString &word)
    {
        static const QRegularExpression variable{R"(^([A-Za-z_][A-Za-z0-9_]*)=(.*)$)"_L1,
                                                 QRegularExpression::DotMatchesEverythingOption};
        const auto match = variable.match(word);
        if (!match.hasMatch())
            return std::nullopt;
        return std::pair{match.captured(1), match.captured(2)};
    }

    // Launch options as the words they were written with, quotes and all
    struct Words
    {
        // Everything before %command%
        QStringList prefix;
        // How many of those set variables: the shell reads NAME=value words as variables up to the first word that
        // isn't one, and a leading bare `env` (without flags), common in Steam launch options, does the same. The
        // wrapper, e.g. "gamemoderun", starts after them.
        qsizetype variablesEnd = 0;
        QStringList arguments;
        bool hasCommand = false;
    };

    Words split(const QString &text)
    {
        Words out;
        const auto at = text.indexOf(command, 0, Qt::CaseInsensitive);
        out.hasCommand = at >= 0;
        out.arguments = tokens(at < 0 ? text : text.mid(at + command.size()));
        if (at < 0)
            return out;

        out.prefix = tokens(text.left(at));
        qsizetype i = 0;
        if (out.prefix.size() > 1 && out.prefix.constFirst() == "env"_L1 && !out.prefix.at(1).startsWith(u'-'))
            ++i;
        while (i < out.prefix.size() && assignmentIn(out.prefix.at(i)))
            ++i;
        out.variablesEnd = i;
        return out;
    }

    // The player's WINEDLLOVERRIDES word with the DLLs in spec added. A plain list becomes one list. One that expands
    // something, like "$WINEDLLOVERRIDES;xinput1_3=n,b", keeps that and gets spec on the end, where Wine reads it last
    // and so lets it decide.
    QString withOverrides(const QString &word, const QString &spec)
    {
        const auto raw = word.mid(word.indexOf(u'=') + 1);
        const auto value = unquoted(raw);
        if (overridesCover(value, spec))
            return word;
        if (!expands(raw))
            return assignment(dllOverrides, mergeOverrides(value, spec));
        if (endsInDoubleQuotes(raw))
        {
            const auto inside = raw.chopped(1);
            return dllOverrides + u'=' + inside + (inside.endsWith(u';') ? QString{} : ";"_L1) + spec + u'"';
        }
        return dllOverrides + u'=' + raw + "\";"_L1 + spec + u'"';
    }
} // namespace

LaunchOptions::Parsed LaunchOptions::parse(const QString &text)
{
    const auto words = split(text);
    Parsed out;
    out.hasCommand = words.hasCommand;
    out.arguments = words.arguments;
    for (qsizetype i = 0; i < words.variablesEnd; ++i)
    {
        const auto variable = assignmentIn(words.prefix.at(i));
        if (!variable)
            continue; // the leading env
        const auto &[name, raw] = *variable;
        // The shell keeps the last value a variable is given
        if (!out.env.contains(name))
            out.envNames << name;
        out.env.insert(name, unquoted(raw));
    }
    out.wrapper = words.prefix.mid(words.variablesEnd).join(u' ');
    return out;
}

QString LaunchOptions::merge(const QStringList &parts)
{
    QStringList envNames;
    QHash<QString, QString> env;
    QString wrapper;
    QStringList argumentUnits;
    QStringList argumentTokens;

    for (const auto &part : parts)
    {
        const auto parsed = parse(part);
        for (const auto &name : parsed.envNames)
        {
            if (!env.contains(name))
            {
                envNames << name;
                env.insert(name, parsed.env.value(name));
            }
            else if (name == dllOverrides)
                env[name] = mergeOverrides(env.value(name), parsed.env.value(name));
        }
        if (wrapper.isEmpty())
            wrapper = parsed.wrapper;
        // What an earlier part asks for isn't asked twice. A part's own arguments all stay, repeats and all: the second
        // -1 in "+fps_max -1 +cl_foo -1" is a value of its own.
        const auto earlier = argumentTokens;
        for (const auto &unit : units(parsed.arguments))
        {
            const auto unitTokens = tokens(unit);
            if (containsSequence(earlier, unitTokens))
                continue;
            argumentUnits << unit;
            argumentTokens += unitTokens;
        }
    }
    return compose(envNames, env, wrapper, argumentUnits);
}

bool LaunchOptions::isSimple(const QString &text)
{
    if (text.count(command, Qt::CaseInsensitive) > 1 || text.contains("$("_L1) || text.contains(u'`'))
        return false;

    QChar quote;
    for (qsizetype i = 0; i < text.size(); ++i)
    {
        const auto c = text.at(i);
        if (!quote.isNull())
        {
            if (quote == u'"' && c == u'\\' && i + 1 < text.size())
                ++i;
            else if (c == quote)
                quote = QChar{};
        }
        else if (c == u'\\')
        {
            if (i + 1 >= text.size())
                return false;
            ++i;
        }
        else if (c == u'"' || c == u'\'')
            quote = c;
        else if (c == u';' || c == u'|' || c == u'&' || c == u'<' || c == u'>')
            return false;
    }
    // An unclosed quote
    return quote.isNull();
}

QStringList LaunchOptions::conflictsIn(const QString &current, const QStringList &conflicts)
{
    QStringList found;
    for (const auto &argument : parse(current).arguments)
        if (conflicts.contains(argument, Qt::CaseInsensitive) && !found.contains(argument, Qt::CaseInsensitive))
            found << argument;
    return found;
}

bool LaunchOptions::covers(const QString &current, const QString &required, const QStringList &conflicts)
{
    const auto have = parse(current);
    const auto want = parse(required);

    for (const auto &name : want.envNames)
    {
        if (!have.env.contains(name))
            return false;
        if (name == dllOverrides ? !overridesCover(have.env.value(name), want.env.value(name)) :
                                   have.env.value(name) != want.env.value(name))
            return false;
    }
    for (const auto &unit : units(want.arguments))
        if (!containsSequence(have.arguments, tokens(unit)))
            return false;

    return conflictsIn(current, conflicts).isEmpty();
}

QString LaunchOptions::combined(const QString &current, const QString &required, const QStringList &conflicts)
{
    if (current.trimmed().isEmpty() || !isSimple(current))
        return merge({required});

    // The player's words stay as they were written, so "$HOME/logs" and "~/x" still mean what they did. Only what the
    // mod needs is added or taken out.
    const auto have = split(current);
    const auto wanted = parse(required);
    auto variables = have.prefix.mid(0, have.variablesEnd);
    auto wrapper = have.prefix.mid(have.variablesEnd);
    const auto nameOf = [](const QString &word) {
        const auto variable = assignmentIn(word);
        return variable ? variable->first : QString{};
    };

    // A variable the mod sets takes the mod's value. The DLL overrides are added to instead.
    for (const auto &name : wanted.envNames)
        if (name != dllOverrides)
            variables.removeIf([&](const QString &word) { return nameOf(word) == name; });
    QStringList added;
    for (const auto &name : wanted.envNames)
    {
        const auto value = wanted.env.value(name);
        // The shell goes by the last one
        auto it =
            std::find_if(variables.rbegin(), variables.rend(), [&](const QString &word) { return nameOf(word) == name; });
        if (name == dllOverrides && it != variables.rend())
            *it = withOverrides(*it, value);
        else
            added << assignment(name, value);
    }
    // After the player's variables and before the wrapper, which would take them for a command
    variables += added;
    if (wrapper.isEmpty() && !wanted.wrapper.isEmpty())
        wrapper = tokens(wanted.wrapper);

    const auto wantedUnits = units(wanted.arguments);
    QStringList kept;
    QStringList keptTokens;
    for (const auto &unit : units(have.arguments))
    {
        const auto flag = flagOf(unit);
        if (conflicts.contains(flag, Qt::CaseInsensitive))
            continue;
        // "-width 1920" makes way for the mod's "-width 1280". Leaving both in would leave it to the game which one counts.
        const bool replaced =
            isFlag(flag) && std::any_of(wantedUnits.cbegin(), wantedUnits.cend(), [&](const QString &wantedUnit) {
                return flagOf(wantedUnit).compare(flag, Qt::CaseInsensitive) == 0 && tokens(wantedUnit) != tokens(unit);
            });
        if (replaced)
            continue;
        kept << unit;
        keptTokens += tokens(unit);
    }
    // Never the player's own arguments, even repeated ones, are taken out as duplicates. Only what the mod asks for and
    // they already have isn't added again.
    for (const auto &unit : wantedUnits)
        if (const auto unitTokens = tokens(unit); !containsSequence(keptTokens, unitTokens))
        {
            kept << unit;
            keptTokens += unitTokens;
        }

    const auto prefix = variables + wrapper;
    const auto arguments = kept.join(u' ');
    // Steam appends options without %command% to the game's own command line. They need it once a variable has to go
    // in front, and keep it where the player wrote it.
    if (prefix.isEmpty() && !have.hasCommand)
        return arguments;
    QStringList bits = prefix;
    bits << command;
    if (!arguments.isEmpty())
        bits << arguments;
    return bits.join(u' ');
}

QList<std::pair<QString, QString>> LaunchOptions::overriddenDlls(const QString &value)
{
    Overrides modes;
    absorbOverrides(modes, value);
    QList<std::pair<QString, QString>> out;
    for (const auto &[mode, dlls] : std::as_const(modes))
        for (const auto &dll : dlls)
            out.push_back({dll, mode});
    return out;
}
