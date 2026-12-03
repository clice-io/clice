module clice;

import :compile.compilation;
import :feature.code_actions.action;

namespace clice::feature::action {

namespace {

/// The characters the text between an escaped literal's quotes spells,
/// when its escapes stand for characters a raw literal writes as they are:
/// a newline, a tab, a backslash, a quote or a question mark; none for any
/// other escape.
std::optional<std::string> unescaped(llvm::StringRef text) {
    std::string value;
    for(std::size_t index = 0; index < text.size(); index += 1) {
        if(text[index] != '\\') {
            value += text[index];
            continue;
        }
        index += 1;
        switch(text[index]) {
            case 'n': value += '\n'; break;
            case 't': value += '\t'; break;
            case '\\':
            case '"':
            case '\'':
            case '?': value += text[index]; break;
            default: return std::nullopt;
        }
    }
    return value;
}

/// The text between a raw literal's parentheses written between the quotes
/// of an escaped one. Clang reads a line break written `\r\n` there as one
/// newline.
std::string escaped(llvm::StringRef value) {
    std::string text;
    for(std::size_t index = 0; index < value.size(); index += 1) {
        auto c = value[index];
        switch(c) {
            case '\\': text += R"(\\)"; break;
            case '"': text += R"(\")"; break;
            case '\n': text += R"(\n)"; break;
            case '\t': text += R"(\t)"; break;
            case '\r':
                if(value.drop_front(index + 1).starts_with('\n')) {
                    text += R"(\n)";
                    index += 1;
                } else {
                    text += R"(\r)";
                }
                break;
            default: text += c;
        }
    }
    return text;
}

}  // namespace

void toggle_raw_string(const Context& ctx, std::vector<CodeAction>& out) {
    auto& unit = ctx.unit;
    const auto* literal = ctx.node.get<clang::StringLiteral>();
    if(const auto* suffixed = ctx.node.get<clang::UserDefinedLiteral>()) {
        if(suffixed->getLiteralOperatorKind() != clang::UserDefinedLiteral::LOK_String) {
            return;
        }
        literal = llvm::cast<clang::StringLiteral>(suffixed->getCookedLiteral()->IgnoreImpCasts());
    }
    std::optional<LocalSourceRange> token;
    for(unsigned index = 0; index < literal->getNumConcatenated() && !token; index += 1) {
        auto range = editable_range(unit, literal->getStrTokenLoc(index));
        if(range && range->contains(ctx.selection)) {
            token = range;
        }
    }
    if(!token) {
        return;
    }

    // The spelling is an encoding prefix, an `R` for a raw literal, the
    // quoted text, and a user-defined suffix.
    auto content = unit.focus_file().content();
    auto spelling = content.substr(token->begin, token->length());
    auto open = spelling.find('"');
    auto close = spelling.rfind('"');
    auto prefix = spelling.take_front(open);
    auto suffix = spelling.drop_front(close + 1);
    std::string text;
    std::string title;
    if(prefix.consume_back("R")) {
        auto parenthesis = spelling.find('(', open);
        auto delimiter = spelling.slice(open + 1, parenthesis);
        auto value = spelling.slice(parenthesis + 1, close - delimiter.size() - 1);
        text = std::format(R"({}"{}"{})", prefix, escaped(value), suffix);
        title = "Convert to escaped string literal";
    } else {
        // Without an escape the raw literal would only be longer.
        auto body = spelling.slice(open + 1, close);
        if(!unit.lang_options().RawStringLiterals || !body.contains('\\')) {
            return;
        }
        auto value = unescaped(body);
        if(!value) {
            return;
        }
        // The literal ends at the first `)` its delimiter and a quote
        // follow.
        std::string delimiter;
        while(llvm::StringRef(*value).contains(std::format(R"x(){}")x", delimiter))) {
            delimiter += '-';
        }
        text = std::format(R"({}R"{}({}){}"{})", prefix, delimiter, *value, delimiter, suffix);
        title = "Convert to raw string literal";
    }
    out.push_back(CodeAction{
        .title = std::move(title),
        .kind = action_kind::toggle_raw_string,
        .edits = {{*token, separated(content, *token, std::move(text))}},
    });
}

}  // namespace clice::feature::action
