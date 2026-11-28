#[derive(Clone, Debug, PartialEq)]
pub enum TokKind {
    Ident(String),
    Num(f64),
    Str(String),
    Eof,

    Local,
    Function,
    If,
    Then,
    Elseif,
    Else,
    End,
    While,
    Do,
    For,
    In,
    Return,
    Break,
    And,
    Or,
    Not,
    True,
    False,
    Nil,

    LParen,
    RParen,
    LBracket,
    RBracket,
    LBrace,
    RBrace,
    Comma,
    Dot,
    DotDot,
    Semi,
    Assign,
    Plus,
    Minus,
    Star,
    Slash,
    DoubleSlash,
    Percent,
    Caret,
    Hash,
    Eq,
    Ne,
    Lt,
    Le,
    Gt,
    Ge,
}

#[derive(Clone, Debug)]
pub struct Token {
    pub kind: TokKind,
    pub line: usize,
}

pub fn tokenize(src: &str) -> Result<Vec<Token>, String> {
    let chars: Vec<char> = src.chars().collect();
    let n = chars.len();
    let mut i = 0;
    let mut line = 1usize;
    let mut tokens = Vec::new();

    while i < n {
        let ch = chars[i];
        if ch == ' ' || ch == '\t' || ch == '\r' {
            i += 1;
            continue;
        }
        if ch == '\n' {
            line += 1;
            i += 1;
            continue;
        }
        // Comments: -- or --[[ ... ]]
        if ch == '-' && i + 1 < n && chars[i + 1] == '-' {
            i += 2;
            if i + 1 < n && chars[i] == '[' && chars[i + 1] == '[' {
                i += 2;
                while i + 1 < n && !(chars[i] == ']' && chars[i + 1] == ']') {
                    if chars[i] == '\n' {
                        line += 1;
                    }
                    i += 1;
                }
                if i + 1 >= n {
                    return Err(format!("line {line}: unterminated block comment"));
                }
                i += 2;
            } else {
                while i < n && chars[i] != '\n' {
                    i += 1;
                }
            }
            continue;
        }

        if ch == '"' || ch == '\'' {
            let quote = ch;
            let start_line = line;
            i += 1;
            let mut s = String::new();
            let mut closed = false;
            while i < n {
                let c = chars[i];
                if c == quote {
                    i += 1;
                    closed = true;
                    break;
                }
                if c == '\n' {
                    return Err(format!("line {start_line}: unterminated string"));
                }
                if c == '\\' {
                    i += 1;
                    if i >= n {
                        return Err(format!("line {start_line}: unterminated escape"));
                    }
                    let esc = match chars[i] {
                        'n' => '\n',
                        't' => '\t',
                        'r' => '\r',
                        '\\' => '\\',
                        '\'' => '\'',
                        '"' => '"',
                        other => other,
                    };
                    s.push(esc);
                    i += 1;
                } else {
                    s.push(c);
                    i += 1;
                }
            }
            if !closed {
                return Err(format!("line {start_line}: unterminated string"));
            }
            tokens.push(Token { kind: TokKind::Str(s), line });
            continue;
        }

        if ch.is_ascii_digit() || (ch == '.' && i + 1 < n && chars[i + 1].is_ascii_digit()) {
            let start = i;
            if ch == '.' {
                i += 1;
            }
            while i < n && chars[i].is_ascii_digit() {
                i += 1;
            }
            if i < n && chars[i] == '.' && i + 1 < n && chars[i + 1] != '.' {
                i += 1;
                while i < n && chars[i].is_ascii_digit() {
                    i += 1;
                }
            }
            if i < n && (chars[i] == 'e' || chars[i] == 'E') {
                i += 1;
                if i < n && (chars[i] == '+' || chars[i] == '-') {
                    i += 1;
                }
                while i < n && chars[i].is_ascii_digit() {
                    i += 1;
                }
            }
            let raw: String = chars[start..i].iter().collect();
            let v: f64 = raw.parse().map_err(|_| format!("line {line}: invalid number '{raw}'"))?;
            tokens.push(Token { kind: TokKind::Num(v), line });
            continue;
        }

        if ch.is_ascii_alphabetic() || ch == '_' {
            let start = i;
            while i < n && (chars[i].is_ascii_alphanumeric() || chars[i] == '_') {
                i += 1;
            }
            let word: String = chars[start..i].iter().collect();
            let kind = match word.as_str() {
                "local" => TokKind::Local,
                "function" => TokKind::Function,
                "if" => TokKind::If,
                "then" => TokKind::Then,
                "elseif" => TokKind::Elseif,
                "else" => TokKind::Else,
                "end" => TokKind::End,
                "while" => TokKind::While,
                "do" => TokKind::Do,
                "for" => TokKind::For,
                "in" => TokKind::In,
                "return" => TokKind::Return,
                "break" => TokKind::Break,
                "and" => TokKind::And,
                "or" => TokKind::Or,
                "not" => TokKind::Not,
                "true" => TokKind::True,
                "false" => TokKind::False,
                "nil" => TokKind::Nil,
                _ => TokKind::Ident(word),
            };
            tokens.push(Token { kind, line });
            continue;
        }

        if i + 1 < n {
            let two = match (ch, chars[i + 1]) {
                ('=', '=') => Some(TokKind::Eq),
                ('~', '=') => Some(TokKind::Ne),
                ('<', '=') => Some(TokKind::Le),
                ('>', '=') => Some(TokKind::Ge),
                ('.', '.') => Some(TokKind::DotDot),
                ('/', '/') => Some(TokKind::DoubleSlash),
                _ => None,
            };
            if let Some(k) = two {
                tokens.push(Token { kind: k, line });
                i += 2;
                continue;
            }
        }

        let k = match ch {
            '(' => TokKind::LParen,
            ')' => TokKind::RParen,
            '[' => TokKind::LBracket,
            ']' => TokKind::RBracket,
            '{' => TokKind::LBrace,
            '}' => TokKind::RBrace,
            ',' => TokKind::Comma,
            '.' => TokKind::Dot,
            ';' => TokKind::Semi,
            '=' => TokKind::Assign,
            '+' => TokKind::Plus,
            '-' => TokKind::Minus,
            '*' => TokKind::Star,
            '/' => TokKind::Slash,
            '%' => TokKind::Percent,
            '^' => TokKind::Caret,
            '#' => TokKind::Hash,
            '<' => TokKind::Lt,
            '>' => TokKind::Gt,
            _ => return Err(format!("line {line}: unexpected character '{ch}'")),
        };
        tokens.push(Token { kind: k, line });
        i += 1;
    }

    tokens.push(Token { kind: TokKind::Eof, line });
    Ok(tokens)
}
