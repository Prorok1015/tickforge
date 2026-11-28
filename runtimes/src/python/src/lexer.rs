#[derive(Clone, Debug, PartialEq)]
pub enum TokKind {
    Ident(String),
    Int(i64),
    Float(f64),
    Str(String),
    FStr(String),
    Newline,
    Indent,
    Dedent,
    Eof,

    // Keywords
    Def,
    If,
    Elif,
    Else,
    While,
    For,
    In,
    Return,
    Break,
    Continue,
    Pass,
    Global,
    Import,
    And,
    Or,
    Not,
    True,
    False,
    NoneLit,

    // Punctuation & Operators
    LParen,
    RParen,
    LBracket,
    RBracket,
    LBrace,
    RBrace,
    Colon,
    Comma,
    Dot,
    Assign,
    PlusAssign,
    MinusAssign,
    StarAssign,
    SlashAssign,
    PercentAssign,
    Plus,
    Minus,
    Star,
    DoubleStar,
    Slash,
    DoubleSlash,
    Percent,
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
    let mut at_line_start = true;
    let mut paren_depth = 0usize;
    let mut indent_stack: Vec<usize> = vec![0];
    let mut tokens: Vec<Token> = Vec::new();

    while i < n {
        if at_line_start && paren_depth == 0 {
            let mut indent = 0usize;
            while i < n {
                match chars[i] {
                    ' ' => {
                        indent += 1;
                        i += 1;
                    }
                    '\t' => {
                        indent += 4;
                        i += 1;
                    }
                    '\r' => {
                        i += 1;
                    }
                    _ => break,
                }
            }
            if i >= n {
                break;
            }
            if chars[i] == '\n' {
                line += 1;
                i += 1;
                continue;
            }
            if chars[i] == '#' {
                while i < n && chars[i] != '\n' {
                    i += 1;
                }
                continue;
            }
            at_line_start = false;
            let cur = *indent_stack.last().unwrap();
            if indent > cur {
                indent_stack.push(indent);
                tokens.push(Token {
                    kind: TokKind::Indent,
                    line,
                });
            } else if indent < cur {
                while let Some(&top) = indent_stack.last() {
                    if indent < top {
                        indent_stack.pop();
                        tokens.push(Token {
                            kind: TokKind::Dedent,
                            line,
                        });
                    } else {
                        break;
                    }
                }
                if *indent_stack.last().unwrap() != indent {
                    return Err(format!("line {line}: inconsistent indentation"));
                }
            }
        }

        if i >= n {
            break;
        }
        let ch = chars[i];
        if ch == ' ' || ch == '\t' || ch == '\r' {
            i += 1;
            continue;
        }
        if ch == '\\' && i + 1 < n && (chars[i + 1] == '\n' || (chars[i + 1] == '\r' && i + 2 < n && chars[i + 2] == '\n')) {
            i += 1;
            if chars[i] == '\r' {
                i += 1;
            }
            i += 1;
            line += 1;
            continue;
        }
        if ch == '#' {
            while i < n && chars[i] != '\n' {
                i += 1;
            }
            continue;
        }
        if ch == '\n' {
            if paren_depth == 0 {
                if !matches!(tokens.last().map(|t| &t.kind), Some(TokKind::Newline | TokKind::Indent | TokKind::Dedent) | None) {
                    tokens.push(Token {
                        kind: TokKind::Newline,
                        line,
                    });
                }
                at_line_start = true;
            }
            line += 1;
            i += 1;
            continue;
        }

        // f-string: f"..." or f'...'
        if (ch == 'f' || ch == 'F') && i + 1 < n && (chars[i + 1] == '"' || chars[i + 1] == '\'') {
            i += 1;
            let s = scan_string(&chars, &mut i, &mut line)?;
            tokens.push(Token {
                kind: TokKind::FStr(s),
                line,
            });
            continue;
        }

        if ch == '"' || ch == '\'' {
            let s = scan_string(&chars, &mut i, &mut line)?;
            tokens.push(Token {
                kind: TokKind::Str(s),
                line,
            });
            continue;
        }

        if ch.is_ascii_digit() || (ch == '.' && i + 1 < n && chars[i + 1].is_ascii_digit()) {
            let start = i;
            let mut is_float = false;
            if ch == '.' {
                is_float = true;
                i += 1;
            }
            while i < n && (chars[i].is_ascii_digit() || chars[i] == '_') {
                i += 1;
            }
            if !is_float && i < n && chars[i] == '.' && (i + 1 >= n || chars[i + 1].is_ascii_digit() || !chars[i + 1].is_ascii_alphabetic()) {
                is_float = true;
                i += 1;
                while i < n && (chars[i].is_ascii_digit() || chars[i] == '_') {
                    i += 1;
                }
            }
            if i < n && (chars[i] == 'e' || chars[i] == 'E') {
                is_float = true;
                i += 1;
                if i < n && (chars[i] == '+' || chars[i] == '-') {
                    i += 1;
                }
                while i < n && (chars[i].is_ascii_digit() || chars[i] == '_') {
                    i += 1;
                }
            }
            let raw: String = chars[start..i].iter().filter(|&&c| c != '_').collect();
            if is_float {
                let v: f64 = raw.parse().map_err(|_| format!("line {line}: invalid float '{raw}'"))?;
                tokens.push(Token { kind: TokKind::Float(v), line });
            } else {
                let v: i64 = raw.parse().map_err(|_| format!("line {line}: invalid integer '{raw}'"))?;
                tokens.push(Token { kind: TokKind::Int(v), line });
            }
            continue;
        }

        if ch.is_ascii_alphabetic() || ch == '_' {
            let start = i;
            while i < n && (chars[i].is_ascii_alphanumeric() || chars[i] == '_') {
                i += 1;
            }
            let word: String = chars[start..i].iter().collect();
            let kind = match word.as_str() {
                "def" => TokKind::Def,
                "if" => TokKind::If,
                "elif" => TokKind::Elif,
                "else" => TokKind::Else,
                "while" => TokKind::While,
                "for" => TokKind::For,
                "in" => TokKind::In,
                "return" => TokKind::Return,
                "break" => TokKind::Break,
                "continue" => TokKind::Continue,
                "pass" => TokKind::Pass,
                "global" => TokKind::Global,
                "import" => TokKind::Import,
                "and" => TokKind::And,
                "or" => TokKind::Or,
                "not" => TokKind::Not,
                "True" => TokKind::True,
                "False" => TokKind::False,
                "None" => TokKind::NoneLit,
                _ => TokKind::Ident(word),
            };
            tokens.push(Token { kind, line });
            continue;
        }

        let two = if i + 1 < n { Some((ch, chars[i + 1])) } else { None };
        if let Some((a, b)) = two {
            let kind2 = match (a, b) {
                ('=', '=') => Some(TokKind::Eq),
                ('!', '=') => Some(TokKind::Ne),
                ('<', '=') => Some(TokKind::Le),
                ('>', '=') => Some(TokKind::Ge),
                ('+', '=') => Some(TokKind::PlusAssign),
                ('-', '=') => Some(TokKind::MinusAssign),
                ('*', '=') => Some(TokKind::StarAssign),
                ('/', '=') => Some(TokKind::SlashAssign),
                ('%', '=') => Some(TokKind::PercentAssign),
                ('*', '*') => Some(TokKind::DoubleStar),
                ('/', '/') => Some(TokKind::DoubleSlash),
                _ => None,
            };
            if let Some(k) = kind2 {
                tokens.push(Token { kind: k, line });
                i += 2;
                continue;
            }
        }

        let kind1 = match ch {
            '(' => { paren_depth += 1; TokKind::LParen }
            ')' => { paren_depth = paren_depth.saturating_sub(1); TokKind::RParen }
            '[' => { paren_depth += 1; TokKind::LBracket }
            ']' => { paren_depth = paren_depth.saturating_sub(1); TokKind::RBracket }
            '{' => { paren_depth += 1; TokKind::LBrace }
            '}' => { paren_depth = paren_depth.saturating_sub(1); TokKind::RBrace }
            ':' => TokKind::Colon,
            ',' => TokKind::Comma,
            '.' => TokKind::Dot,
            '=' => TokKind::Assign,
            '+' => TokKind::Plus,
            '-' => TokKind::Minus,
            '*' => TokKind::Star,
            '/' => TokKind::Slash,
            '%' => TokKind::Percent,
            '<' => TokKind::Lt,
            '>' => TokKind::Gt,
            _ => return Err(format!("line {line}: unexpected character '{ch}'")),
        };
        tokens.push(Token { kind: kind1, line });
        i += 1;
    }

    if !matches!(tokens.last().map(|t| &t.kind), Some(TokKind::Newline | TokKind::Dedent) | None) {
        tokens.push(Token { kind: TokKind::Newline, line });
    }
    while indent_stack.len() > 1 {
        indent_stack.pop();
        tokens.push(Token { kind: TokKind::Dedent, line });
    }
    tokens.push(Token { kind: TokKind::Eof, line });
    Ok(tokens)
}

fn scan_string(chars: &[char], i: &mut usize, line: &mut usize) -> Result<String, String> {
    let quote = chars[*i];
    let start_line = *line;
    *i += 1;
    // Triple-quoted string support
    let triple = *i + 1 < chars.len() && chars[*i] == quote && chars[*i + 1] == quote;
    if triple {
        *i += 2;
    }
    let mut out = String::new();
    while *i < chars.len() {
        let c = chars[*i];
        if triple {
            if c == quote && *i + 2 < chars.len() && chars[*i + 1] == quote && chars[*i + 2] == quote {
                *i += 3;
                return Ok(out);
            }
            if c == '\n' {
                *line += 1;
            }
            out.push(c);
            *i += 1;
            continue;
        }
        if c == quote {
            *i += 1;
            return Ok(out);
        }
        if c == '\n' {
            return Err(format!("line {start_line}: unterminated string literal"));
        }
        if c == '\\' {
            *i += 1;
            if *i >= chars.len() {
                return Err(format!("line {start_line}: unterminated escape"));
            }
            let esc = match chars[*i] {
                'n' => '\n',
                't' => '\t',
                'r' => '\r',
                '\\' => '\\',
                '\'' => '\'',
                '"' => '"',
                '0' => '\0',
                other => other,
            };
            out.push(esc);
            *i += 1;
        } else {
            out.push(c);
            *i += 1;
        }
    }
    Err(format!("line {start_line}: unterminated string literal"))
}
