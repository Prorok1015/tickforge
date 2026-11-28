#[derive(Clone, Debug, PartialEq)]
pub enum TokenKind {
    Ident(String),
    Int(i64),
    Float(f64),
    Str(String),
    Kw(Kw),

    // Punctuation & operators
    Plus,
    Minus,
    Star,
    Slash,
    Percent,
    Amp,
    Pipe,
    Caret,
    Shl,
    Shr,
    AmpCaret,

    PlusEq,
    MinusEq,
    StarEq,
    SlashEq,
    PercentEq,
    AmpEq,
    PipeEq,
    CaretEq,
    ShlEq,
    ShrEq,

    PlusPlus,
    MinusMinus,

    AndAnd,
    OrOr,
    Bang,

    EqEq,
    NotEq,
    Lt,
    Le,
    Gt,
    Ge,

    Assign,
    ColonAssign,
    Ellipsis,

    LParen,
    RParen,
    LBracket,
    RBracket,
    LBrace,
    RBrace,
    Comma,
    Dot,
    Semi,
    Colon,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kw {
    Package,
    Import,
    Const,
    Var,
    Type,
    Struct,
    Func,
    If,
    Else,
    For,
    Range,
    Switch,
    Case,
    Default,
    Break,
    Continue,
    Return,
    Fallthrough,
    Map,
    True,
    False,
    Nil,
    Iota,
}

#[derive(Clone, Debug)]
pub struct Token {
    pub kind: TokenKind,
    pub line: usize,
}

fn keyword_for(s: &str) -> Option<Kw> {
    match s {
        "package" => Some(Kw::Package),
        "import" => Some(Kw::Import),
        "const" => Some(Kw::Const),
        "var" => Some(Kw::Var),
        "type" => Some(Kw::Type),
        "struct" => Some(Kw::Struct),
        "func" => Some(Kw::Func),
        "if" => Some(Kw::If),
        "else" => Some(Kw::Else),
        "for" => Some(Kw::For),
        "range" => Some(Kw::Range),
        "switch" => Some(Kw::Switch),
        "case" => Some(Kw::Case),
        "default" => Some(Kw::Default),
        "break" => Some(Kw::Break),
        "continue" => Some(Kw::Continue),
        "return" => Some(Kw::Return),
        "fallthrough" => Some(Kw::Fallthrough),
        "map" => Some(Kw::Map),
        "true" => Some(Kw::True),
        "false" => Some(Kw::False),
        "nil" => Some(Kw::Nil),
        "iota" => Some(Kw::Iota),
        _ => None,
    }
}

fn inserts_semi_after(kind: &TokenKind) -> bool {
    matches!(
        kind,
        TokenKind::Ident(_)
            | TokenKind::Int(_)
            | TokenKind::Float(_)
            | TokenKind::Str(_)
            | TokenKind::Kw(
                Kw::Break | Kw::Continue | Kw::Fallthrough | Kw::Return | Kw::True | Kw::False | Kw::Nil | Kw::Iota
            )
            | TokenKind::PlusPlus
            | TokenKind::MinusMinus
            | TokenKind::RParen
            | TokenKind::RBracket
            | TokenKind::RBrace
    )
}

pub fn tokenize(src: &str) -> Result<Vec<Token>, String> {
    let bytes = src.as_bytes();
    let n = bytes.len();
    let mut i = 0usize;
    let mut line = 1usize;
    let mut out: Vec<Token> = Vec::new();

    let maybe_insert_semi = |out: &mut Vec<Token>, ln: usize| {
        if let Some(last) = out.last() {
            if inserts_semi_after(&last.kind) {
                out.push(Token {
                    kind: TokenKind::Semi,
                    line: ln,
                });
            }
        }
    };

    while i < n {
        let b = bytes[i];
        if b == b' ' || b == b'\t' || b == b'\r' {
            i += 1;
            continue;
        }
        if b == b'\n' {
            maybe_insert_semi(&mut out, line);
            line += 1;
            i += 1;
            continue;
        }

        // Line comment
        if b == b'/' && i + 1 < n && bytes[i + 1] == b'/' {
            i += 2;
            while i < n && bytes[i] != b'\n' {
                i += 1;
            }
            continue;
        }

        // Block comment
        if b == b'/' && i + 1 < n && bytes[i + 1] == b'*' {
            i += 2;
            let start_line = line;
            let mut saw_nl = false;
            let mut closed = false;
            while i + 1 < n {
                if bytes[i] == b'\n' {
                    line += 1;
                    saw_nl = true;
                }
                if bytes[i] == b'*' && bytes[i + 1] == b'/' {
                    i += 2;
                    closed = true;
                    break;
                }
                i += 1;
            }
            if !closed {
                return Err(format!("line {start_line}: unterminated block comment"));
            }
            if saw_nl {
                maybe_insert_semi(&mut out, line);
            }
            continue;
        }

        // Raw string literal
        if b == b'`' {
            let start_line = line;
            i += 1;
            let mut s = String::new();
            let mut closed = false;
            while i < n {
                if bytes[i] == b'`' {
                    i += 1;
                    closed = true;
                    break;
                }
                if bytes[i] == b'\r' {
                    i += 1;
                    continue;
                }
                if bytes[i] == b'\n' {
                    line += 1;
                }
                let ch = src[i..].chars().next().unwrap();
                s.push(ch);
                i += ch.len_utf8();
            }
            if !closed {
                return Err(format!("line {start_line}: unterminated raw string"));
            }
            out.push(Token {
                kind: TokenKind::Str(s),
                line: start_line,
            });
            continue;
        }

        // Interpreted string literal
        if b == b'"' {
            let start_line = line;
            i += 1;
            let mut s = String::new();
            let mut closed = false;
            while i < n {
                let c = bytes[i];
                if c == b'"' {
                    i += 1;
                    closed = true;
                    break;
                }
                if c == b'\n' {
                    return Err(format!("line {start_line}: newline in string literal"));
                }
                if c == b'\\' {
                    i += 1;
                    if i >= n {
                        return Err(format!("line {start_line}: unterminated escape"));
                    }
                    let esc = bytes[i];
                    i += 1;
                    match esc {
                        b'n' => s.push('\n'),
                        b'r' => s.push('\r'),
                        b't' => s.push('\t'),
                        b'\\' => s.push('\\'),
                        b'"' => s.push('"'),
                        b'a' => s.push('\x07'),
                        b'b' => s.push('\x08'),
                        b'f' => s.push('\x0c'),
                        b'v' => s.push('\x0b'),
                        b'x' => {
                            if i + 2 > n {
                                return Err(format!("line {start_line}: invalid \\x escape"));
                            }
                            let hex = &src[i..i + 2];
                            let v = u8::from_str_radix(hex, 16)
                                .map_err(|_| format!("line {start_line}: invalid \\x escape"))?;
                            s.push(v as char);
                            i += 2;
                        }
                        b'u' => {
                            if i + 4 > n {
                                return Err(format!("line {start_line}: invalid \\u escape"));
                            }
                            let hex = &src[i..i + 4];
                            let cp = u32::from_str_radix(hex, 16)
                                .map_err(|_| format!("line {start_line}: invalid \\u escape"))?;
                            let ch = char::from_u32(cp)
                                .ok_or_else(|| format!("line {start_line}: invalid unicode escape"))?;
                            s.push(ch);
                            i += 4;
                        }
                        other => return Err(format!("line {start_line}: unknown escape '\\{}'", other as char)),
                    }
                } else {
                    let ch = src[i..].chars().next().unwrap();
                    s.push(ch);
                    i += ch.len_utf8();
                }
            }
            if !closed {
                return Err(format!("line {start_line}: unterminated string literal"));
            }
            out.push(Token {
                kind: TokenKind::Str(s),
                line: start_line,
            });
            continue;
        }

        // Rune literal
        if b == b'\'' {
            let start_line = line;
            i += 1;
            if i >= n {
                return Err(format!("line {start_line}: unterminated rune literal"));
            }
            let ch = if bytes[i] == b'\\' {
                i += 1;
                if i >= n {
                    return Err(format!("line {start_line}: unterminated rune escape"));
                }
                let esc = bytes[i];
                i += 1;
                match esc {
                    b'n' => '\n',
                    b'r' => '\r',
                    b't' => '\t',
                    b'\\' => '\\',
                    b'\'' => '\'',
                    b'0' => '\0',
                    other => other as char,
                }
            } else {
                let c = src[i..].chars().next().unwrap();
                i += c.len_utf8();
                c
            };
            if i >= n || bytes[i] != b'\'' {
                return Err(format!("line {start_line}: invalid rune literal"));
            }
            i += 1;
            out.push(Token {
                kind: TokenKind::Int(ch as i64),
                line: start_line,
            });
            continue;
        }

        // Number literal (including .5)
        if b.is_ascii_digit() || (b == b'.' && i + 1 < n && bytes[i + 1].is_ascii_digit()) {
            let start = i;
            let mut is_float = b == b'.';
            if b == b'0' && i + 1 < n && matches!(bytes[i + 1], b'x' | b'X' | b'b' | b'B' | b'o' | b'O') {
                let prefix = bytes[i + 1].to_ascii_lowercase();
                i += 2;
                let dig_start = i;
                while i < n && (bytes[i].is_ascii_alphanumeric() || bytes[i] == b'_') {
                    i += 1;
                }
                let cleaned: String = src[dig_start..i].chars().filter(|&c| c != '_').collect();
                let radix = match prefix {
                    b'x' => 16,
                    b'b' => 2,
                    _ => 8,
                };
                let val = i64::from_str_radix(&cleaned, radix)
                    .map_err(|_| format!("line {line}: invalid integer literal '{}'", &src[start..i]))?;
                out.push(Token {
                    kind: TokenKind::Int(val),
                    line,
                });
                continue;
            }
            while i < n && (bytes[i].is_ascii_digit() || bytes[i] == b'_') {
                i += 1;
            }
            if i < n && bytes[i] == b'.' {
                is_float = true;
                i += 1;
                while i < n && (bytes[i].is_ascii_digit() || bytes[i] == b'_') {
                    i += 1;
                }
            }
            if i < n && (bytes[i] == b'e' || bytes[i] == b'E') {
                is_float = true;
                i += 1;
                if i < n && (bytes[i] == b'+' || bytes[i] == b'-') {
                    i += 1;
                }
                while i < n && (bytes[i].is_ascii_digit() || bytes[i] == b'_') {
                    i += 1;
                }
            }
            let cleaned: String = src[start..i].chars().filter(|&c| c != '_').collect();
            if is_float {
                let val: f64 = cleaned
                    .parse()
                    .map_err(|_| format!("line {line}: invalid float literal '{}'", &src[start..i]))?;
                out.push(Token {
                    kind: TokenKind::Float(val),
                    line,
                });
            } else {
                let val: i64 = cleaned
                    .parse()
                    .map_err(|_| format!("line {line}: invalid integer literal '{}'", &src[start..i]))?;
                out.push(Token {
                    kind: TokenKind::Int(val),
                    line,
                });
            }
            continue;
        }

        // Identifier or keyword
        if b.is_ascii_alphabetic() || b == b'_' {
            let start = i;
            i += 1;
            while i < n && (bytes[i].is_ascii_alphanumeric() || bytes[i] == b'_') {
                i += 1;
            }
            let text = &src[start..i];
            let kind = match keyword_for(text) {
                Some(kw) => TokenKind::Kw(kw),
                None => TokenKind::Ident(text.to_string()),
            };
            out.push(Token { kind, line });
            continue;
        }

        // Multi-char operators
        let two = if i + 1 < n { Some([b, bytes[i + 1]]) } else { None };
        let three = if i + 2 < n { Some([b, bytes[i + 1], bytes[i + 2]]) } else { None };
        if three == Some(*b"...") {
            out.push(Token {
                kind: TokenKind::Ellipsis,
                line,
            });
            i += 3;
            continue;
        }
        if three == Some(*b"<<=") {
            out.push(Token {
                kind: TokenKind::ShlEq,
                line,
            });
            i += 3;
            continue;
        }
        if three == Some(*b">>=") {
            out.push(Token {
                kind: TokenKind::ShrEq,
                line,
            });
            i += 3;
            continue;
        }
        if let Some(pair) = two {
            let matched = match &pair {
                b":=" => Some(TokenKind::ColonAssign),
                b"==" => Some(TokenKind::EqEq),
                b"!=" => Some(TokenKind::NotEq),
                b"<=" => Some(TokenKind::Le),
                b">=" => Some(TokenKind::Ge),
                b"&&" => Some(TokenKind::AndAnd),
                b"||" => Some(TokenKind::OrOr),
                b"++" => Some(TokenKind::PlusPlus),
                b"--" => Some(TokenKind::MinusMinus),
                b"+=" => Some(TokenKind::PlusEq),
                b"-=" => Some(TokenKind::MinusEq),
                b"*=" => Some(TokenKind::StarEq),
                b"/=" => Some(TokenKind::SlashEq),
                b"%=" => Some(TokenKind::PercentEq),
                b"&=" => Some(TokenKind::AmpEq),
                b"|=" => Some(TokenKind::PipeEq),
                b"^=" => Some(TokenKind::CaretEq),
                b"<<" => Some(TokenKind::Shl),
                b">>" => Some(TokenKind::Shr),
                b"&^" => Some(TokenKind::AmpCaret),
                _ => None,
            };
            if let Some(kind) = matched {
                out.push(Token { kind, line });
                i += 2;
                continue;
            }
        }

        let single = match b {
            b'+' => TokenKind::Plus,
            b'-' => TokenKind::Minus,
            b'*' => TokenKind::Star,
            b'/' => TokenKind::Slash,
            b'%' => TokenKind::Percent,
            b'&' => TokenKind::Amp,
            b'|' => TokenKind::Pipe,
            b'^' => TokenKind::Caret,
            b'!' => TokenKind::Bang,
            b'<' => TokenKind::Lt,
            b'>' => TokenKind::Gt,
            b'=' => TokenKind::Assign,
            b'(' => TokenKind::LParen,
            b')' => TokenKind::RParen,
            b'[' => TokenKind::LBracket,
            b']' => TokenKind::RBracket,
            b'{' => TokenKind::LBrace,
            b'}' => TokenKind::RBrace,
            b',' => TokenKind::Comma,
            b'.' => TokenKind::Dot,
            b';' => TokenKind::Semi,
            b':' => TokenKind::Colon,
            _ => return Err(format!("line {line}: unexpected character '{}'", b as char)),
        };
        out.push(Token { kind: single, line });
        i += 1;
    }

    maybe_insert_semi(&mut out, line);
    Ok(out)
}
