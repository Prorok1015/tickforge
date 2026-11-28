use crate::lexer::{TokKind, Token};

#[derive(Clone, Debug)]
pub enum BinOp {
    Add, Sub, Mul, Div, FloorDiv, Mod, Pow, Concat,
    Eq, Ne, Lt, Le, Gt, Ge, And, Or,
}

#[derive(Clone, Debug)]
pub enum UnOp { Neg, Not, Len }

#[derive(Clone, Debug)]
pub enum TableField {
    Keyed(Expr, Expr),
    Array(Expr),
}

#[derive(Clone, Debug)]
pub struct Expr {
    pub line: usize,
    pub kind: ExprKind,
}

#[derive(Clone, Debug)]
pub enum ExprKind {
    Nil,
    Bool(bool),
    Num(f64),
    Str(String),
    Var(String),
    Table(Vec<TableField>),
    Unary { op: UnOp, rhs: Box<Expr> },
    Binary { op: BinOp, lhs: Box<Expr>, rhs: Box<Expr> },
    Attr { obj: Box<Expr>, name: String },
    Index { obj: Box<Expr>, idx: Box<Expr> },
    Call { callee: Box<Expr>, args: Vec<Expr> },
}

#[derive(Clone, Debug)]
pub enum LValue {
    Var(String),
    Attr { obj: Expr, name: String },
    Index { obj: Expr, idx: Expr },
}

#[derive(Clone, Debug)]
pub struct Stmt {
    pub line: usize,
    pub kind: StmtKind,
}

#[derive(Clone, Debug)]
pub enum StmtKind {
    Break,
    Return(Vec<Expr>),
    LocalAssign { names: Vec<String>, values: Vec<Expr> },
    Assign { targets: Vec<LValue>, values: Vec<Expr> },
    Expr(Expr),
    If { branches: Vec<(Expr, Vec<Stmt>)>, else_body: Vec<Stmt> },
    While { cond: Expr, body: Vec<Stmt> },
    ForNum { var: String, start: Expr, stop: Expr, step: Option<Expr>, body: Vec<Stmt> },
    FuncDef { is_local: bool, name: String, params: Vec<String>, body: Vec<Stmt> },
}

pub fn parse_chunk(tokens: &[Token]) -> Result<Vec<Stmt>, String> {
    let mut p = Parser { tokens, pos: 0 };
    p.parse_block(&[])
}

struct Parser<'a> {
    tokens: &'a [Token],
    pos: usize,
}

impl<'a> Parser<'a> {
    fn peek(&self) -> &Token {
        &self.tokens[self.pos.min(self.tokens.len() - 1)]
    }
    fn line(&self) -> usize { self.peek().line }
    fn advance(&mut self) -> &Token {
        let idx = self.pos.min(self.tokens.len() - 1);
        if self.pos < self.tokens.len() - 1 { self.pos += 1; }
        &self.tokens[idx]
    }
    fn eat(&mut self, k: &TokKind) -> bool {
        if &self.peek().kind == k { self.advance(); true } else { false }
    }
    fn expect(&mut self, k: &TokKind, msg: &str) -> Result<(), String> {
        if self.eat(k) { Ok(()) } else { Err(format!("line {}: expected {msg}, got {:?}", self.line(), self.peek().kind)) }
    }
    fn ident(&mut self, msg: &str) -> Result<String, String> {
        let line = self.line();
        match &self.advance().kind {
            TokKind::Ident(s) => Ok(s.clone()),
            other => Err(format!("line {line}: expected {msg}, got {other:?}")),
        }
    }

    fn parse_block(&mut self, stop: &[TokKind]) -> Result<Vec<Stmt>, String> {
        let mut stmts = Vec::new();
        loop {
            while self.eat(&TokKind::Semi) {}
            if matches!(self.peek().kind, TokKind::Eof) || stop.contains(&self.peek().kind) {
                break;
            }
            stmts.push(self.parse_stmt()?);
        }
        Ok(stmts)
    }

    fn parse_stmt(&mut self) -> Result<Stmt, String> {
        let line = self.line();
        match &self.peek().kind {
            TokKind::Break => { self.advance(); Ok(Stmt { line, kind: StmtKind::Break }) }
            TokKind::Return => {
                self.advance();
                let mut vals = Vec::new();
                if !matches!(self.peek().kind, TokKind::Eof | TokKind::End | TokKind::Else | TokKind::Elseif | TokKind::Semi) {
                    vals = self.parse_expr_list()?;
                }
                Ok(Stmt { line, kind: StmtKind::Return(vals) })
            }
            TokKind::If => {
                self.advance();
                let mut branches = Vec::new();
                let cond = self.parse_expr()?;
                self.expect(&TokKind::Then, "'then'")?;
                let body = self.parse_block(&[TokKind::Elseif, TokKind::Else, TokKind::End])?;
                branches.push((cond, body));
                while self.eat(&TokKind::Elseif) {
                    let c = self.parse_expr()?;
                    self.expect(&TokKind::Then, "'then'")?;
                    let b = self.parse_block(&[TokKind::Elseif, TokKind::Else, TokKind::End])?;
                    branches.push((c, b));
                }
                let else_body = if self.eat(&TokKind::Else) {
                    self.parse_block(&[TokKind::End])?
                } else {
                    Vec::new()
                };
                self.expect(&TokKind::End, "'end'")?;
                Ok(Stmt { line, kind: StmtKind::If { branches, else_body } })
            }
            TokKind::While => {
                self.advance();
                let cond = self.parse_expr()?;
                self.expect(&TokKind::Do, "'do'")?;
                let body = self.parse_block(&[TokKind::End])?;
                self.expect(&TokKind::End, "'end'")?;
                Ok(Stmt { line, kind: StmtKind::While { cond, body } })
            }
            TokKind::For => {
                self.advance();
                let var = self.ident("loop variable")?;
                self.expect(&TokKind::Assign, "'='")?;
                let start = self.parse_expr()?;
                self.expect(&TokKind::Comma, "','")?;
                let stop = self.parse_expr()?;
                let step = if self.eat(&TokKind::Comma) { Some(self.parse_expr()?) } else { None };
                self.expect(&TokKind::Do, "'do'")?;
                let body = self.parse_block(&[TokKind::End])?;
                self.expect(&TokKind::End, "'end'")?;
                Ok(Stmt { line, kind: StmtKind::ForNum { var, start, stop, step, body } })
            }
            TokKind::Function => {
                self.advance();
                let name = self.ident("function name")?;
                let (params, body) = self.parse_func_body()?;
                Ok(Stmt { line, kind: StmtKind::FuncDef { is_local: false, name, params, body } })
            }
            TokKind::Local => {
                self.advance();
                if self.eat(&TokKind::Function) {
                    let name = self.ident("function name")?;
                    let (params, body) = self.parse_func_body()?;
                    return Ok(Stmt { line, kind: StmtKind::FuncDef { is_local: true, name, params, body } });
                }
                let mut names = vec![self.ident("local name")?];
                while self.eat(&TokKind::Comma) {
                    names.push(self.ident("local name")?);
                }
                let values = if self.eat(&TokKind::Assign) { self.parse_expr_list()? } else { Vec::new() };
                Ok(Stmt { line, kind: StmtKind::LocalAssign { names, values } })
            }
            _ => {
                let first = self.parse_suffixed()?;
                if self.eat(&TokKind::Comma) {
                    let mut targets = vec![expr_to_lval(first)?];
                    loop {
                        targets.push(expr_to_lval(self.parse_suffixed()?)?);
                        if !self.eat(&TokKind::Comma) { break; }
                    }
                    self.expect(&TokKind::Assign, "'='")?;
                    let values = self.parse_expr_list()?;
                    Ok(Stmt { line, kind: StmtKind::Assign { targets, values } })
                } else if self.eat(&TokKind::Assign) {
                    let targets = vec![expr_to_lval(first)?];
                    let values = self.parse_expr_list()?;
                    Ok(Stmt { line, kind: StmtKind::Assign { targets, values } })
                } else {
                    Ok(Stmt { line, kind: StmtKind::Expr(first) })
                }
            }
        }
    }

    fn parse_func_body(&mut self) -> Result<(Vec<String>, Vec<Stmt>), String> {
        self.expect(&TokKind::LParen, "'('")?;
        let mut params = Vec::new();
        while !self.eat(&TokKind::RParen) {
            params.push(self.ident("parameter name")?);
            if !self.eat(&TokKind::Comma) {
                self.expect(&TokKind::RParen, "')' or ','")?;
                break;
            }
        }
        let body = self.parse_block(&[TokKind::End])?;
        self.expect(&TokKind::End, "'end'")?;
        Ok((params, body))
    }

    fn parse_expr_list(&mut self) -> Result<Vec<Expr>, String> {
        let mut out = vec![self.parse_expr()?];
        while self.eat(&TokKind::Comma) {
            out.push(self.parse_expr()?);
        }
        Ok(out)
    }

    fn parse_expr(&mut self) -> Result<Expr, String> { self.parse_or() }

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
        let mut lhs = self.parse_cmp()?;
        while self.eat(&TokKind::And) {
            let line = lhs.line;
            let rhs = self.parse_cmp()?;
            lhs = Expr { line, kind: ExprKind::Binary { op: BinOp::And, lhs: Box::new(lhs), rhs: Box::new(rhs) } };
        }
        Ok(lhs)
    }

    fn parse_cmp(&mut self) -> Result<Expr, String> {
        let mut lhs = self.parse_concat()?;
        loop {
            let line = lhs.line;
            let op = match &self.peek().kind {
                TokKind::Eq => Some(BinOp::Eq),
                TokKind::Ne => Some(BinOp::Ne),
                TokKind::Lt => Some(BinOp::Lt),
                TokKind::Le => Some(BinOp::Le),
                TokKind::Gt => Some(BinOp::Gt),
                TokKind::Ge => Some(BinOp::Ge),
                _ => None,
            };
            if let Some(op) = op {
                self.advance();
                let rhs = self.parse_concat()?;
                lhs = Expr { line, kind: ExprKind::Binary { op, lhs: Box::new(lhs), rhs: Box::new(rhs) } };
            } else {
                break;
            }
        }
        Ok(lhs)
    }

    fn parse_concat(&mut self) -> Result<Expr, String> {
        let lhs = self.parse_add()?;
        if self.eat(&TokKind::DotDot) {
            let line = lhs.line;
            let rhs = self.parse_concat()?;
            Ok(Expr { line, kind: ExprKind::Binary { op: BinOp::Concat, lhs: Box::new(lhs), rhs: Box::new(rhs) } })
        } else {
            Ok(lhs)
        }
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
        } else if self.eat(&TokKind::Not) {
            let rhs = self.parse_unary()?;
            Ok(Expr { line, kind: ExprKind::Unary { op: UnOp::Not, rhs: Box::new(rhs) } })
        } else if self.eat(&TokKind::Hash) {
            let rhs = self.parse_unary()?;
            Ok(Expr { line, kind: ExprKind::Unary { op: UnOp::Len, rhs: Box::new(rhs) } })
        } else {
            self.parse_pow()
        }
    }

    fn parse_pow(&mut self) -> Result<Expr, String> {
        let lhs = self.parse_suffixed()?;
        if self.eat(&TokKind::Caret) {
            let line = lhs.line;
            let rhs = self.parse_unary()?;
            Ok(Expr { line, kind: ExprKind::Binary { op: BinOp::Pow, lhs: Box::new(lhs), rhs: Box::new(rhs) } })
        } else {
            Ok(lhs)
        }
    }

    fn parse_suffixed(&mut self) -> Result<Expr, String> {
        let mut expr = self.parse_primary()?;
        loop {
            let line = expr.line;
            if self.eat(&TokKind::Dot) {
                let name = self.ident("field name")?;
                expr = Expr { line, kind: ExprKind::Attr { obj: Box::new(expr), name } };
            } else if self.eat(&TokKind::LBracket) {
                let idx = self.parse_expr()?;
                self.expect(&TokKind::RBracket, "']'")?;
                expr = Expr { line, kind: ExprKind::Index { obj: Box::new(expr), idx: Box::new(idx) } };
            } else if self.eat(&TokKind::LParen) {
                let mut args = Vec::new();
                while !self.eat(&TokKind::RParen) {
                    args.push(self.parse_expr()?);
                    if !self.eat(&TokKind::Comma) {
                        self.expect(&TokKind::RParen, "')' or ','")?;
                        break;
                    }
                }
                expr = Expr { line, kind: ExprKind::Call { callee: Box::new(expr), args } };
            } else {
                break;
            }
        }
        Ok(expr)
    }

    fn parse_primary(&mut self) -> Result<Expr, String> {
        let tok = self.advance().clone();
        let line = tok.line;
        match tok.kind {
            TokKind::Nil => Ok(Expr { line, kind: ExprKind::Nil }),
            TokKind::True => Ok(Expr { line, kind: ExprKind::Bool(true) }),
            TokKind::False => Ok(Expr { line, kind: ExprKind::Bool(false) }),
            TokKind::Num(v) => Ok(Expr { line, kind: ExprKind::Num(v) }),
            TokKind::Str(s) => Ok(Expr { line, kind: ExprKind::Str(s) }),
            TokKind::Ident(s) => Ok(Expr { line, kind: ExprKind::Var(s) }),
            TokKind::LParen => {
                let e = self.parse_expr()?;
                self.expect(&TokKind::RParen, "')'")?;
                Ok(e)
            }
            TokKind::LBrace => {
                let mut fields = Vec::new();
                while !self.eat(&TokKind::RBrace) {
                    if self.eat(&TokKind::LBracket) {
                        let k = self.parse_expr()?;
                        self.expect(&TokKind::RBracket, "']'")?;
                        self.expect(&TokKind::Assign, "'='")?;
                        let v = self.parse_expr()?;
                        fields.push(TableField::Keyed(k, v));
                    } else {
                        let e = self.parse_expr()?;
                        if let ExprKind::Var(kname) = &e.kind {
                            if self.eat(&TokKind::Assign) {
                                let v = self.parse_expr()?;
                                fields.push(TableField::Keyed(Expr { line, kind: ExprKind::Str(kname.clone()) }, v));
                            } else {
                                fields.push(TableField::Array(e));
                            }
                        } else {
                            fields.push(TableField::Array(e));
                        }
                    }
                    if !self.eat(&TokKind::Comma) && !self.eat(&TokKind::Semi) {
                        self.expect(&TokKind::RBrace, "'}' or ','")?;
                        break;
                    }
                }
                Ok(Expr { line, kind: ExprKind::Table(fields) })
            }
            other => Err(format!("line {line}: unexpected token {other:?}")),
        }
    }
}

fn expr_to_lval(e: Expr) -> Result<LValue, String> {
    let line = e.line;
    match e.kind {
        ExprKind::Var(s) => Ok(LValue::Var(s)),
        ExprKind::Attr { obj, name } => Ok(LValue::Attr { obj: *obj, name }),
        ExprKind::Index { obj, idx } => Ok(LValue::Index { obj: *obj, idx: *idx }),
        _ => Err(format!("line {line}: invalid assignment target")),
    }
}
