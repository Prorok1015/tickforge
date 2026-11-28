use crate::lexer::{tokenize, TokKind, Token};

#[derive(Clone, Debug)]
pub enum BinOp {
    Add,
    Sub,
    Mul,
    Div,
    FloorDiv,
    Mod,
    Pow,
    Eq,
    Ne,
    Lt,
    Le,
    Gt,
    Ge,
    In,
    NotIn,
    And,
    Or,
}

#[derive(Clone, Debug)]
pub enum UnOp {
    Neg,
    Pos,
    Not,
}

#[derive(Clone, Debug)]
pub enum FPart {
    Lit(String),
    Expr { expr: Expr, fmt: Option<String> },
}

#[derive(Clone, Debug)]
pub struct Expr {
    pub line: usize,
    pub kind: ExprKind,
}

#[derive(Clone, Debug)]
pub enum ExprKind {
    NoneLit,
    Bool(bool),
    Int(i64),
    Float(f64),
    Str(String),
    FStr(Vec<FPart>),
    Var(String),
    List(Vec<Expr>),
    Tuple(Vec<Expr>),
    Dict(Vec<(Expr, Expr)>),
    Unary { op: UnOp, rhs: Box<Expr> },
    Binary { op: BinOp, lhs: Box<Expr>, rhs: Box<Expr> },
    Ternary { cond: Box<Expr>, then_e: Box<Expr>, else_e: Box<Expr> },
    Attr { obj: Box<Expr>, name: String },
    Index { obj: Box<Expr>, idx: Box<Expr> },
    Slice { obj: Box<Expr>, start: Option<Box<Expr>>, end: Option<Box<Expr>> },
    Call { callee: Box<Expr>, args: Vec<Expr>, kwargs: Vec<(String, Expr)> },
}

#[derive(Clone, Debug)]
pub enum Target {
    Var(String),
    Tuple(Vec<Target>),
    Index { obj: Expr, idx: Expr },
    Attr { obj: Expr, name: String },
}

#[derive(Clone, Debug)]
pub struct Param {
    pub name: String,
    pub default: Option<Expr>,
}

#[derive(Clone, Debug)]
pub struct Stmt {
    pub line: usize,
    pub kind: StmtKind,
}

#[derive(Clone, Debug)]
pub enum StmtKind {
    Pass,
    Break,
    Continue,
    Import(String),
    Global(Vec<String>),
    Return(Option<Expr>),
    Expr(Expr),
    Assign { target: Target, value: Expr },
    AugAssign { target: Target, op: BinOp, value: Expr },
    If { branches: Vec<(Expr, Vec<Stmt>)>, else_body: Vec<Stmt> },
    While { cond: Expr, body: Vec<Stmt> },
    For { target: Target, iter: Expr, body: Vec<Stmt> },
    Def { name: String, params: Vec<Param>, body: Vec<Stmt> },
}

pub fn parse_module(tokens: &[Token]) -> Result<Vec<Stmt>, String> {
    let mut p = Parser { tokens, pos: 0 };
    p.parse_stmts(false)
}

struct Parser<'a> {
    tokens: &'a [Token],
    pos: usize,
}

impl<'a> Parser<'a> {
    fn peek(&self) -> &Token {
        &self.tokens[self.pos.min(self.tokens.len() - 1)]
    }

    fn line(&self) -> usize {
        self.peek().line
    }

    fn advance(&mut self) -> &Token {
        let idx = self.pos.min(self.tokens.len() - 1);
        if self.pos < self.tokens.len() - 1 {
            self.pos += 1;
        }
        &self.tokens[idx]
    }

    fn eat(&mut self, kind: &TokKind) -> bool {
        if &self.peek().kind == kind {
            self.advance();
            true
        } else {
            false
        }
    }

    fn expect(&mut self, kind: &TokKind, msg: &str) -> Result<(), String> {
        if self.eat(kind) {
            Ok(())
        } else {
            Err(format!("line {}: expected {msg}, got {:?}", self.line(), self.peek().kind))
        }
    }

    fn skip_newlines(&mut self) {
        while self.eat(&TokKind::Newline) {}
    }

    fn parse_stmts(&mut self, in_block: bool) -> Result<Vec<Stmt>, String> {
        let mut stmts = Vec::new();
        loop {
            self.skip_newlines();
            match &self.peek().kind {
                TokKind::Eof => break,
                TokKind::Dedent if in_block => {
                    self.advance();
                    break;
                }
                TokKind::Dedent => {
                    return Err(format!("line {}: unexpected dedent", self.line()));
                }
                _ => stmts.push(self.parse_stmt()?),
            }
        }
        Ok(stmts)
    }

    fn parse_block(&mut self) -> Result<Vec<Stmt>, String> {
        self.expect(&TokKind::Colon, "':'")?;
        if self.eat(&TokKind::Newline) {
            self.skip_newlines();
            self.expect(&TokKind::Indent, "indented block")?;
            self.parse_stmts(true)
        } else {
            let s = self.parse_simple_stmt()?;
            self.eat(&TokKind::Newline);
            Ok(vec![s])
        }
    }

    fn parse_stmt(&mut self) -> Result<Stmt, String> {
        let line = self.line();
        match &self.peek().kind {
            TokKind::If => {
                self.advance();
                let mut branches = Vec::new();
                let cond = self.parse_expr()?;
                let body = self.parse_block()?;
                branches.push((cond, body));
                while self.eat(&TokKind::Elif) {
                    let c = self.parse_expr()?;
                    let b = self.parse_block()?;
                    branches.push((c, b));
                }
                let else_body = if self.eat(&TokKind::Else) {
                    self.parse_block()?
                } else {
                    Vec::new()
                };
                Ok(Stmt { line, kind: StmtKind::If { branches, else_body } })
            }
            TokKind::While => {
                self.advance();
                let cond = self.parse_expr()?;
                let body = self.parse_block()?;
                Ok(Stmt { line, kind: StmtKind::While { cond, body } })
            }
            TokKind::For => {
                self.advance();
                let target = self.parse_target_list()?;
                self.expect(&TokKind::In, "'in'")?;
                let iter = self.parse_tuple_or_expr()?;
                let body = self.parse_block()?;
                Ok(Stmt { line, kind: StmtKind::For { target, iter, body } })
            }
            TokKind::Def => {
                self.advance();
                let name = match &self.advance().kind {
                    TokKind::Ident(s) => s.clone(),
                    other => return Err(format!("line {line}: expected function name, got {other:?}")),
                };
                self.expect(&TokKind::LParen, "'('")?;
                let mut params = Vec::new();
                while !self.eat(&TokKind::RParen) {
                    let pname = match &self.advance().kind {
                        TokKind::Ident(s) => s.clone(),
                        other => return Err(format!("line {line}: expected parameter name, got {other:?}")),
                    };
                    let default = if self.eat(&TokKind::Assign) {
                        Some(self.parse_expr()?)
                    } else {
                        None
                    };
                    params.push(Param { name: pname, default });
                    if !self.eat(&TokKind::Comma) {
                        self.expect(&TokKind::RParen, "')' or ','")?;
                        break;
                    }
                }
                let body = self.parse_block()?;
                Ok(Stmt { line, kind: StmtKind::Def { name, params, body } })
            }
            _ => {
                let s = self.parse_simple_stmt()?;
                if !matches!(self.peek().kind, TokKind::Newline | TokKind::Eof | TokKind::Dedent) {
                    return Err(format!("line {}: expected newline, got {:?}", self.line(), self.peek().kind));
                }
                self.eat(&TokKind::Newline);
                Ok(s)
            }
        }
    }

    fn parse_simple_stmt(&mut self) -> Result<Stmt, String> {
        let line = self.line();
        match &self.peek().kind {
            TokKind::Pass => { self.advance(); Ok(Stmt { line, kind: StmtKind::Pass }) }
            TokKind::Break => { self.advance(); Ok(Stmt { line, kind: StmtKind::Break }) }
            TokKind::Continue => { self.advance(); Ok(Stmt { line, kind: StmtKind::Continue }) }
            TokKind::Import => {
                self.advance();
                let name = match &self.advance().kind {
                    TokKind::Ident(s) => s.clone(),
                    other => return Err(format!("line {line}: expected module name, got {other:?}")),
                };
                Ok(Stmt { line, kind: StmtKind::Import(name) })
            }
            TokKind::Global => {
                self.advance();
                let mut names = Vec::new();
                loop {
                    let name = match &self.advance().kind {
                        TokKind::Ident(s) => s.clone(),
                        other => return Err(format!("line {line}: expected variable name, got {other:?}")),
                    };
                    names.push(name);
                    if !self.eat(&TokKind::Comma) {
                        break;
                    }
                }
                Ok(Stmt { line, kind: StmtKind::Global(names) })
            }
            TokKind::Return => {
                self.advance();
                let val = if matches!(self.peek().kind, TokKind::Newline | TokKind::Eof | TokKind::Dedent) {
                    None
                } else {
                    Some(self.parse_tuple_or_expr()?)
                };
                Ok(Stmt { line, kind: StmtKind::Return(val) })
            }
            _ => {
                let lhs = self.parse_tuple_or_expr()?;
                match &self.peek().kind {
                    TokKind::Assign => {
                        self.advance();
                        let value = self.parse_tuple_or_expr()?;
                        let target = expr_to_target(lhs)?;
                        Ok(Stmt { line, kind: StmtKind::Assign { target, value } })
                    }
                    TokKind::PlusAssign | TokKind::MinusAssign | TokKind::StarAssign | TokKind::SlashAssign | TokKind::PercentAssign => {
                        let op = match &self.advance().kind {
                            TokKind::PlusAssign => BinOp::Add,
                            TokKind::MinusAssign => BinOp::Sub,
                            TokKind::StarAssign => BinOp::Mul,
                            TokKind::SlashAssign => BinOp::Div,
                            TokKind::PercentAssign => BinOp::Mod,
                            _ => unreachable!(),
                        };
                        let value = self.parse_expr()?;
                        let target = expr_to_target(lhs)?;
                        Ok(Stmt { line, kind: StmtKind::AugAssign { target, op, value } })
                    }
                    _ => Ok(Stmt { line, kind: StmtKind::Expr(lhs) }),
                }
            }
        }
    }

    fn parse_target_list(&mut self) -> Result<Target, String> {
        let first = expr_to_target(self.parse_postfix()?)?;
        if !self.eat(&TokKind::Comma) {
            return Ok(first);
        }
        let mut items = vec![first];
        while !matches!(self.peek().kind, TokKind::In | TokKind::Assign) {
            items.push(expr_to_target(self.parse_postfix()?)?);
            if !self.eat(&TokKind::Comma) {
                break;
            }
        }
        Ok(Target::Tuple(items))
    }

    fn parse_tuple_or_expr(&mut self) -> Result<Expr, String> {
        let line = self.line();
        let first = self.parse_expr()?;
        if !self.eat(&TokKind::Comma) {
            return Ok(first);
        }
        let mut items = vec![first];
        while !matches!(
            self.peek().kind,
            TokKind::Newline | TokKind::Eof | TokKind::Dedent | TokKind::Assign | TokKind::Colon | TokKind::RParen | TokKind::RBracket
        ) {
            items.push(self.parse_expr()?);
            if !self.eat(&TokKind::Comma) {
                break;
            }
        }
        Ok(Expr { line, kind: ExprKind::Tuple(items) })
    }

    fn parse_expr(&mut self) -> Result<Expr, String> {
        let line = self.line();
        let e = self.parse_or()?;
        if self.eat(&TokKind::If) {
            let cond = self.parse_or()?;
            self.expect(&TokKind::Else, "'else'")?;
            let else_e = self.parse_expr()?;
            Ok(Expr {
                line,
                kind: ExprKind::Ternary {
                    cond: Box::new(cond),
                    then_e: Box::new(e),
                    else_e: Box::new(else_e),
                },
            })
        } else {
            Ok(e)
        }
    }

    fn parse_or(&mut self) -> Result<Expr, String> {
        let mut lhs = self.parse_and()?;
        while self.eat(&TokKind::Or) {
            let line = lhs.line;
            let rhs = self.parse_and()?;
            lhs = Expr { line, kind: ExprKind::Binary { op: BinOp::Or, lhs: Box::new(lhs), rhs: Box::new(rhs) } };
        }
        Ok(lhs)
    }

    fn parse_and(&mut self) -> Result<Expr, String> {
        let mut lhs = self.parse_not()?;
        while self.eat(&TokKind::And) {
            let line = lhs.line;
            let rhs = self.parse_not()?;
            lhs = Expr { line, kind: ExprKind::Binary { op: BinOp::And, lhs: Box::new(lhs), rhs: Box::new(rhs) } };
        }
        Ok(lhs)
    }

    fn parse_not(&mut self) -> Result<Expr, String> {
        let line = self.line();
        if self.eat(&TokKind::Not) {
            let rhs = self.parse_not()?;
            Ok(Expr { line, kind: ExprKind::Unary { op: UnOp::Not, rhs: Box::new(rhs) } })
        } else {
            self.parse_cmp()
        }
    }

    fn parse_cmp(&mut self) -> Result<Expr, String> {
        let mut lhs = self.parse_add()?;
        loop {
            let line = lhs.line;
            let op = match &self.peek().kind {
                TokKind::Eq => Some(BinOp::Eq),
                TokKind::Ne => Some(BinOp::Ne),
                TokKind::Lt => Some(BinOp::Lt),
                TokKind::Le => Some(BinOp::Le),
                TokKind::Gt => Some(BinOp::Gt),
                TokKind::Ge => Some(BinOp::Ge),
                TokKind::In => Some(BinOp::In),
                TokKind::Not => {
                    self.advance();
                    self.expect(&TokKind::In, "'in' after 'not'")?;
                    let rhs = self.parse_add()?;
                    lhs = Expr { line, kind: ExprKind::Binary { op: BinOp::NotIn, lhs: Box::new(lhs), rhs: Box::new(rhs) } };
                    continue;
                }
                _ => None,
            };
            if let Some(op) = op {
                self.advance();
                let rhs = self.parse_add()?;
                lhs = Expr { line, kind: ExprKind::Binary { op, lhs: Box::new(lhs), rhs: Box::new(rhs) } };
            } else {
                break;
            }
        }
        Ok(lhs)
    }

    fn parse_add(&mut self) -> Result<Expr, String> {
        let mut lhs = self.parse_mul()?;
        loop {
            let line = lhs.line;
            let op = match &self.peek().kind {
                TokKind::Plus => Some(BinOp::Add),
                TokKind::Minus => Some(BinOp::Sub),
                _ => None,
            };
            if let Some(op) = op {
                self.advance();
                let rhs = self.parse_mul()?;
                lhs = Expr { line, kind: ExprKind::Binary { op, lhs: Box::new(lhs), rhs: Box::new(rhs) } };
            } else {
                break;
            }
        }
        Ok(lhs)
    }

    fn parse_mul(&mut self) -> Result<Expr, String> {
        let mut lhs = self.parse_unary()?;
        loop {
            let line = lhs.line;
            let op = match &self.peek().kind {
                TokKind::Star => Some(BinOp::Mul),
                TokKind::Slash => Some(BinOp::Div),
                TokKind::DoubleSlash => Some(BinOp::FloorDiv),
                TokKind::Percent => Some(BinOp::Mod),
                _ => None,
            };
            if let Some(op) = op {
                self.advance();
                let rhs = self.parse_unary()?;
                lhs = Expr { line, kind: ExprKind::Binary { op, lhs: Box::new(lhs), rhs: Box::new(rhs) } };
            } else {
                break;
            }
        }
        Ok(lhs)
    }

    fn parse_unary(&mut self) -> Result<Expr, String> {
        let line = self.line();
        if self.eat(&TokKind::Minus) {
            let rhs = self.parse_unary()?;
            Ok(Expr { line, kind: ExprKind::Unary { op: UnOp::Neg, rhs: Box::new(rhs) } })
        } else if self.eat(&TokKind::Plus) {
            let rhs = self.parse_unary()?;
            Ok(Expr { line, kind: ExprKind::Unary { op: UnOp::Pos, rhs: Box::new(rhs) } })
        } else {
            self.parse_pow()
        }
    }

    fn parse_pow(&mut self) -> Result<Expr, String> {
        let lhs = self.parse_postfix()?;
        if self.eat(&TokKind::DoubleStar) {
            let line = lhs.line;
            let rhs = self.parse_unary()?;
            Ok(Expr { line, kind: ExprKind::Binary { op: BinOp::Pow, lhs: Box::new(lhs), rhs: Box::new(rhs) } })
        } else {
            Ok(lhs)
        }
    }

    fn parse_postfix(&mut self) -> Result<Expr, String> {
        let mut expr = self.parse_atom()?;
        loop {
            let line = expr.line;
            if self.eat(&TokKind::Dot) {
                let name = match &self.advance().kind {
                    TokKind::Ident(s) => s.clone(),
                    other => return Err(format!("line {line}: expected attribute name, got {other:?}")),
                };
                expr = Expr { line, kind: ExprKind::Attr { obj: Box::new(expr), name } };
            } else if self.eat(&TokKind::LBracket) {
                if self.eat(&TokKind::Colon) {
                    let end = if self.eat(&TokKind::RBracket) {
                        None
                    } else {
                        let e = self.parse_expr()?;
                        self.expect(&TokKind::RBracket, "']'")?;
                        Some(Box::new(e))
                    };
                    expr = Expr { line, kind: ExprKind::Slice { obj: Box::new(expr), start: None, end } };
                } else {
                    let first = self.parse_expr()?;
                    if self.eat(&TokKind::Colon) {
                        let end = if self.eat(&TokKind::RBracket) {
                            None
                        } else {
                            let e = self.parse_expr()?;
                            self.expect(&TokKind::RBracket, "']'")?;
                            Some(Box::new(e))
                        };
                        expr = Expr { line, kind: ExprKind::Slice { obj: Box::new(expr), start: Some(Box::new(first)), end } };
                    } else {
                        self.expect(&TokKind::RBracket, "']'")?;
                        expr = Expr { line, kind: ExprKind::Index { obj: Box::new(expr), idx: Box::new(first) } };
                    }
                }
            } else if self.eat(&TokKind::LParen) {
                let mut args = Vec::new();
                let mut kwargs = Vec::new();
                while !self.eat(&TokKind::RParen) {
                    let arg = self.parse_expr()?;
                    if let ExprKind::Var(ref kname) = arg.kind {
                        if self.eat(&TokKind::Assign) {
                            let val = self.parse_expr()?;
                            kwargs.push((kname.clone(), val));
                        } else {
                            if !kwargs.is_empty() {
                                return Err(format!("line {line}: positional argument follows keyword argument"));
                            }
                            args.push(arg);
                        }
                    } else {
                        if !kwargs.is_empty() {
                            return Err(format!("line {line}: positional argument follows keyword argument"));
                        }
                        args.push(arg);
                    }
                    if !self.eat(&TokKind::Comma) {
                        self.expect(&TokKind::RParen, "')' or ','")?;
                        break;
                    }
                }
                expr = Expr { line, kind: ExprKind::Call { callee: Box::new(expr), args, kwargs } };
            } else {
                break;
            }
        }
        Ok(expr)
    }

    fn parse_atom(&mut self) -> Result<Expr, String> {
        let tok = self.advance().clone();
        let line = tok.line;
        match tok.kind {
            TokKind::NoneLit => Ok(Expr { line, kind: ExprKind::NoneLit }),
            TokKind::True => Ok(Expr { line, kind: ExprKind::Bool(true) }),
            TokKind::False => Ok(Expr { line, kind: ExprKind::Bool(false) }),
            TokKind::Int(v) => Ok(Expr { line, kind: ExprKind::Int(v) }),
            TokKind::Float(v) => Ok(Expr { line, kind: ExprKind::Float(v) }),
            TokKind::Str(s) => Ok(Expr { line, kind: ExprKind::Str(s) }),
            TokKind::FStr(raw) => {
                let parts = parse_fstring(&raw, line)?;
                Ok(Expr { line, kind: ExprKind::FStr(parts) })
            }
            TokKind::Ident(s) => Ok(Expr { line, kind: ExprKind::Var(s) }),
            TokKind::LParen => {
                if self.eat(&TokKind::RParen) {
                    return Ok(Expr { line, kind: ExprKind::Tuple(Vec::new()) });
                }
                let first = self.parse_expr()?;
                if self.eat(&TokKind::Comma) {
                    let mut items = vec![first];
                    while !self.eat(&TokKind::RParen) {
                        items.push(self.parse_expr()?);
                        if !self.eat(&TokKind::Comma) {
                            self.expect(&TokKind::RParen, "')'")?;
                            break;
                        }
                    }
                    Ok(Expr { line, kind: ExprKind::Tuple(items) })
                } else {
                    self.expect(&TokKind::RParen, "')'")?;
                    Ok(first)
                }
            }
            TokKind::LBracket => {
                let mut items = Vec::new();
                while !self.eat(&TokKind::RBracket) {
                    items.push(self.parse_expr()?);
                    if !self.eat(&TokKind::Comma) {
                        self.expect(&TokKind::RBracket, "']'")?;
                        break;
                    }
                }
                Ok(Expr { line, kind: ExprKind::List(items) })
            }
            TokKind::LBrace => {
                let mut pairs = Vec::new();
                while !self.eat(&TokKind::RBrace) {
                    let k = self.parse_expr()?;
                    self.expect(&TokKind::Colon, "':'")?;
                    let v = self.parse_expr()?;
                    pairs.push((k, v));
                    if !self.eat(&TokKind::Comma) {
                        self.expect(&TokKind::RBrace, "'}'")?;
                        break;
                    }
                }
                Ok(Expr { line, kind: ExprKind::Dict(pairs) })
            }
            other => Err(format!("line {line}: unexpected token {other:?}")),
        }
    }
}

fn expr_to_target(e: Expr) -> Result<Target, String> {
    let line = e.line;
    match e.kind {
        ExprKind::Var(name) => Ok(Target::Var(name)),
        ExprKind::Tuple(items) => {
            let mut out = Vec::with_capacity(items.len());
            for item in items {
                out.push(expr_to_target(item)?);
            }
            Ok(Target::Tuple(out))
        }
        ExprKind::Index { obj, idx } => Ok(Target::Index { obj: *obj, idx: *idx }),
        ExprKind::Attr { obj, name } => Ok(Target::Attr { obj: *obj, name }),
        _ => Err(format!("line {line}: invalid assignment target")),
    }
}

fn parse_fstring(raw: &str, line: usize) -> Result<Vec<FPart>, String> {
    let chars: Vec<char> = raw.chars().collect();
    let mut parts = Vec::new();
    let mut lit = String::new();
    let mut i = 0;
    while i < chars.len() {
        if chars[i] == '{' {
            if i + 1 < chars.len() && chars[i + 1] == '{' {
                lit.push('{');
                i += 2;
                continue;
            }
            if !lit.is_empty() {
                parts.push(FPart::Lit(std::mem::take(&mut lit)));
            }
            i += 1;
            let start = i;
            let mut depth = 1usize;
            let mut colon_pos = None;
            while i < chars.len() && depth > 0 {
                match chars[i] {
                    '{' => depth += 1,
                    '}' => {
                        depth -= 1;
                        if depth == 0 {
                            break;
                        }
                    }
                    ':' if depth == 1 && colon_pos.is_none() => colon_pos = Some(i),
                    _ => {}
                }
                i += 1;
            }
            if depth != 0 {
                return Err(format!("line {line}: unclosed '{{' in f-string"));
            }
            let (expr_end, fmt) = match colon_pos {
                Some(cp) => (cp, Some(chars[cp + 1..i].iter().collect())),
                None => (i, None),
            };
            let expr_src: String = chars[start..expr_end].iter().collect();
            let toks = tokenize(&expr_src)?;
            let mut p = Parser { tokens: &toks, pos: 0 };
            let expr = p.parse_expr()?;
            parts.push(FPart::Expr { expr, fmt });
            i += 1;
        } else if chars[i] == '}' && i + 1 < chars.len() && chars[i + 1] == '}' {
            lit.push('}');
            i += 2;
        } else {
            lit.push(chars[i]);
            i += 1;
        }
    }
    if !lit.is_empty() {
        parts.push(FPart::Lit(lit));
    }
    Ok(parts)
}
