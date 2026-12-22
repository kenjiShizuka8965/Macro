#pragma once
// CSS Syntax Module Level 3 (https://www.w3.org/TR/css-syntax-3/): the tokenizer and the parser that browsers use.
// Strings, escapes, comments, url(), nested blocks and functions, and error recovery all behave as in a browser:
// a `}` inside a string does not end a rule, a bad declaration is skipped up to its `;`, an unclosed block ends at
// the end of the sheet.
//
//   for (const css::Rule& r : css::ParseStylesheet(text)) {
//       if (r.at) { /* r.name = "media", r.prelude, r.block (ParseRuleList / ParseDeclarationList it) */ }
//       else { /* r.prelude = the selector list; css::ParseDeclarationList(r.block) */ }
//   }
//
// Values stay as component values (tokens, blocks, functions); Serialize turns them back into canonical text
// (comments gone, whitespace collapsed) for the value parsers that read text.
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace macro::ui::css {

enum class TokenType : std::uint8_t {
    Ident, Function, AtKeyword, Hash, String, BadString, Url, BadUrl, Delim, Number, Percentage, Dimension,
    Whitespace, CDO, CDC, Colon, Semicolon, Comma, LeftSquare, RightSquare, LeftParen, RightParen, LeftCurly, RightCurly,
    EndOfFile,
};

struct Token {
    TokenType type = TokenType::EndOfFile;
    std::string value;   ///< ident / function / at-keyword / hash name, string or url contents, delim character, dimension unit
    std::string repr;    ///< numbers: the digits as written ("1.50", "+3", "1e3")
    double number = 0;   ///< number / percentage / dimension
    bool integer = false; ///< number type "integer" (no '.' or exponent)
    bool hashId = false;  ///< hash type "id" (the name would be a valid identifier)
};

std::vector<Token> Tokenize(std::string_view css);

struct ComponentValue {
    enum class Kind : std::uint8_t { Token, Block, Function } kind = Kind::Token;
    Token token;                          ///< Kind::Token
    char open = 0;                        ///< Kind::Block: '{', '[' or '('
    std::string name;                     ///< Kind::Function: its name (lower case not applied)
    std::vector<ComponentValue> children; ///< Block / Function contents
    bool Is(TokenType t) const { return kind == Kind::Token && token.type == t; }
    bool IsIdent(std::string_view lowerName) const; ///< an ident token, ASCII case-insensitive
};

struct Declaration {
    std::string name;                  ///< as written (custom properties keep their case; others: lower-case it to compare)
    std::vector<ComponentValue> value; ///< trimmed, without the !important
    bool important = false;
};

struct Rule {
    bool at = false;                     ///< an at-rule (@media ...) rather than a qualified rule (selector { ... })
    std::string name;                    ///< at-rule name without '@'
    std::vector<ComponentValue> prelude; ///< the selector list, or the at-rule's prelude
    bool hasBlock = false;               ///< false: an at-rule ended by ';' (@import, @layer a, b;)
    std::vector<ComponentValue> block;   ///< the {...} contents
};

/// A whole style sheet (top level: <!-- --> are ignored, as in a <style> element).
std::vector<Rule> ParseStylesheet(std::string_view css);
/// The rules inside a block (@media / @layer / @supports contents).
std::vector<Rule> ParseRuleList(const std::vector<ComponentValue>& block);
/// Declarations of a style attribute or a rule's block. At-rules and other junk inside are skipped (as browsers do).
std::vector<Declaration> ParseDeclarationList(std::string_view text);
std::vector<Declaration> ParseDeclarationList(const std::vector<ComponentValue>& block);

/// Canonical text: comments gone, whitespace runs collapsed to one space and trimmed, strings re-quoted.
std::string Serialize(const std::vector<ComponentValue>& values);
std::string Serialize(const ComponentValue& value);
/// Splits at top-level commas (selector lists, comma-separated values); each part trimmed of whitespace.
std::vector<std::vector<ComponentValue>> SplitCommas(const std::vector<ComponentValue>& values);
/// Without leading / trailing whitespace tokens.
std::vector<ComponentValue> Trimmed(const std::vector<ComponentValue>& values);

} // namespace macro::ui::css
