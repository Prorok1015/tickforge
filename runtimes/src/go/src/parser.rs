use crate::lexer::{Kw, Token, TokenKind};

#[derive(Clone, Debug)]
pub enum TypeExpr {
    Named(String),
    Slice(Box<TypeExpr>),
    Array(Box<TypeExpr>, usize),
    Map(#[allow(dead_code)] Box<TypeExpr>, Box<TypeExpr>),
    Ptr(Box<TypeExpr>),
}

#[derive(Clone, Debug)]
pub struct Param {
    pub name: String,
    pub ty: TypeExpr,
    pub variadic: bool,
}

#[derive(Clone, Debug)]
pub struct FieldDecl {
    pub name: String,
    pub ty: TypeExpr,
}

#[derive(Clone, Debug)]
pub enum TopDecl {
    Const(Vec<VarSpec>),
    Var(Vec<VarSpec>),
    Struct {
        name: String,
        fields: Vec<FieldDecl>,
    },
    Func(FuncDecl),
}

#[derive(Clone, Debug)]
pub struct VarSpec {
    pub names: Vec<String>,
    pub ty: Option<TypeExpr>,
    pub values: Vec<Expr>,
    pub line: usize,
}

#[derive(Clone, Debug)]
pub struct FuncDecl {
    pub receiver_type: Option<String>,
    pub receiver_name: Option<String>,
    pub name: String,
    pub params: Vec<Param>,
    pub named_returns: Vec<(String, TypeExpr)>,
    pub body: Vec<Stmt>,
    pub line: usize,
}

#[derive(Clone, Debug)]
pub struct Program {
    pub decls: Vec<TopDecl>,
}

#[derive(Clone, Debug)]
pub struct Stmt {
    pub line: usize,
    pub kind: StmtKind,
}

#[derive(Clone, Debug)]
pub enum StmtKind {
    Block(Vec<Stmt>),
    Var(Vec<VarSpec>),
    Const(Vec<VarSpec>),
    ShortDecl {
        names: Vec<String>,
        values: Vec<Expr>,
    },
    Assign {
        targets: Vec<Expr>,
        values: Vec<Expr>,
    },
    AugAssign {
        target: Expr,
        op: BinOp,
        value: Expr,
    },
    IncDec {
        target: Expr,
        inc: bool,
    },
    Expr(Expr),
    If {
        init: Option<Box<Stmt>>,
        cond: Expr,
        then_body: Vec<Stmt>,
        else_body: Vec<Stmt>,
    },
    For {
        init: Option<Box<Stmt>>,
        cond: Option<Expr>,
        post: Option<Box<Stmt>>,
        body: Vec<Stmt>,
    },
    ForRange {
        key: Option<String>,
        val: Option<String>,
        assign_existing: bool,
        iter: Expr,
        body: Vec<Stmt>,
    },
    Switch {
        init: Option<Box<Stmt>>,
        tag: Option<Expr>,
        cases: Vec<(Vec<Expr>, Vec<Stmt>)>,
        default_body: Option<Vec<Stmt>>,
    },
    Return(Vec<Expr>),
    Break,
    Continue,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum UnOp {
    Neg,
    Pos,
    Not,
    BitNot,
    Addr,
    Deref,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BinOp {
    Add,
    Sub,
    Mul,
    Div,
    Mod,
    BitAnd,
    BitOr,
    BitXor,
    BitClear,
    Shl,
    Shr,
    Eq,
    Ne,
    Lt,
    Le,
    Gt,
    Ge,
    And,
    Or,
}

#[derive(Clone, Debug)]
pub struct CompElem {
    pub key: Option<Expr>,
    pub val: Expr,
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
    Int(i64),
    Float(f64),
    Str(String),
    Iota,
    Ident(String),
    TypeArg(TypeExpr),
    CompositeLit {
        ty: Option<TypeExpr>,
        elems: Vec<CompElem>,
    },
    Field {
        obj: Box<Expr>,
        name: String,
    },
    Index {
        obj: Box<Expr>,
        idx: Box<Expr>,
    },
    Slice {
        obj: Box<Expr>,
        lo: Option<Box<Expr>>,
        hi: Option<Box<Expr>>,
    },
    Call {
        callee: Box<Expr>,
        args: Vec<Expr>,
    },
    Unary {
        op: UnOp,
        rhs: Box<Expr>,
    },
    Binary {
        op: BinOp,
        lhs: Box<Expr>,
        rhs: Box<Expr>,
    },
}

struct Parser<'a> {
    tokens: &'a [Token],
    pos: usize,
}

impl<'a> Parser<'a> {
    fn new(tokens: &'a [Token]) -> Self {
        Self { tokens, pos: 0 }
    }

    fn at_eof(&self) -> bool {
        self.pos >= self.tokens.len()
    }

    fn peek(&self) -> Option<&TokenKind> {
        self.tokens.get(self.pos).map(|t| &t.kind)
    }

    fn peek_n(&self, n: usize) -> Option<&TokenKind> {
        self.tokens.get(self.pos + n).map(|t| &t.kind)
    }

    fn line(&self) -> usize {
        self.tokens
            .get(self.pos)
            .or_else(|| self.tokens.last())
            .map(|t| t.line)
            .unwrap_or(1)
    }

    fn next(&mut self) -> Result<&Token, String> {
        if self.pos >= self.tokens.len() {
            return Err(format!("line {}: unexpected end of file", self.line()));
        }
        let tok = &self.tokens[self.pos];
        self.pos += 1;
        Ok(tok)
    }

    fn skip_semis(&mut self) {
        while matches!(self.peek(), Some(TokenKind::Semi)) {
            self.pos += 1;
        }
    }

    fn expect_semi(&mut self) -> Result<(), String> {
        match self.peek() {
            Some(TokenKind::Semi) => {
                self.pos += 1;
                self.skip_semis();
                Ok(())
            }
            Some(TokenKind::RBrace) | Some(TokenKind::RParen) | None => Ok(()),
            _ => Err(format!("line {}: expected ';' or newline", self.line())),
        }
    }

    fn expect_kw(&mut self, kw: Kw, what: &str) -> Result<usize, String> {
        let ln = self.line();
        match self.peek() {
            Some(TokenKind::Kw(k)) if *k == kw => {
                self.pos += 1;
                Ok(ln)
            }
            _ => Err(format!("line {ln}: expected {what}")),
        }
    }

    fn expect_ident(&mut self, what: &str) -> Result<String, String> {
        let ln = self.line();
        match self.next()?.kind.clone() {
            TokenKind::Ident(s) => Ok(s),
            _ => Err(format!("line {ln}: expected {what}")),
        }
    }

    fn eat(&mut self, kind: &TokenKind) -> bool {
        if self.peek() == Some(kind) {
            self.pos += 1;
            true
        } else {
            false
        }
    }

    fn expect(&mut self, kind: &TokenKind, what: &str) -> Result<(), String> {
        let ln = self.line();
        if self.eat(kind) {
            Ok(())
        } else {
            Err(format!("line {ln}: expected {what}"))
        }
    }

    fn parse_program(&mut self) -> Result<Program, String> {
        self.skip_semis();
        if matches!(self.peek(), Some(TokenKind::Kw(Kw::Package))) {
            self.pos += 1;
            let _pkg = self.expect_ident("package name")?;
            self.expect_semi()?;
        }

        while matches!(self.peek(), Some(TokenKind::Kw(Kw::Import))) {
            self.parse_import()?;
            self.skip_semis();
        }

        let mut decls = Vec::new();
        while !self.at_eof() {
            self.skip_semis();
            if self.at_eof() {
                break;
            }
            match self.peek() {
                Some(TokenKind::Kw(Kw::Const)) => {
                    decls.push(TopDecl::Const(self.parse_var_or_const_decl(true)?));
                }
                Some(TokenKind::Kw(Kw::Var)) => {
                    decls.push(TopDecl::Var(self.parse_var_or_const_decl(false)?));
                }
                Some(TokenKind::Kw(Kw::Type)) => {
                    if let Some(d) = self.parse_type_decl()? {
                        decls.push(d);
                    }
                }
                Some(TokenKind::Kw(Kw::Func)) => {
                    decls.push(TopDecl::Func(self.parse_func_decl()?));
                }
                _ => {
                    return Err(format!(
                        "line {}: unexpected top-level token {:?}",
                        self.line(),
                        self.peek()
                    ));
                }
            }
            self.skip_semis();
        }
        Ok(Program { decls })
    }

    fn parse_import(&mut self) -> Result<(), String> {
        self.expect_kw(Kw::Import, "'import'")?;
        let check_path = |path: &str, ln: usize| -> Result<(), String> {
            match path {
                "tickforge_strategy/tf" | "tf" | "math" | "fmt" | "strings" => Ok(()),
                other => Err(format!(
                    "line {ln}: unsupported import '{other}' (supported: tickforge_strategy/tf, math, fmt, strings)"
                )),
            }
        };
        if self.eat(&TokenKind::LParen) {
            self.skip_semis();
            while !self.eat(&TokenKind::RParen) {
                let ln = self.line();
                if matches!(self.peek(), Some(TokenKind::Ident(_)) | Some(TokenKind::Dot)) {
                    self.pos += 1;
                }
                match self.next()?.kind.clone() {
                    TokenKind::Str(p) => check_path(&p, ln)?,
                    _ => return Err(format!("line {ln}: expected import path string")),
                }
                self.expect_semi()?;
            }
        } else {
            let ln = self.line();
            if matches!(self.peek(), Some(TokenKind::Ident(_)) | Some(TokenKind::Dot)) {
                self.pos += 1;
            }
            match self.next()?.kind.clone() {
                TokenKind::Str(p) => check_path(&p, ln)?,
                _ => return Err(format!("line {ln}: expected import path string")),
            }
        }
        self.expect_semi()
    }

    fn parse_type_decl(&mut self) -> Result<Option<TopDecl>, String> {
        self.expect_kw(Kw::Type, "'type'")?;
        let name = self.expect_ident("type name")?;
        if self.eat(&TokenKind::Assign) {
            let _ = self.parse_type()?;
            self.expect_semi()?;
            return Ok(None);
        }
        if self.eat(&TokenKind::Kw(Kw::Struct)) {
            self.expect(&TokenKind::LBrace, "'{'")?;
            self.skip_semis();
            let mut fields = Vec::new();
            while !self.eat(&TokenKind::RBrace) {
                let mut names = vec![self.expect_ident("struct field name")?];
                while self.eat(&TokenKind::Comma) {
                    names.push(self.expect_ident("struct field name")?);
                }
                let ty = self.parse_type()?;
                for f in names {
                    fields.push(FieldDecl { name: f, ty: ty.clone() });
                }
                if matches!(self.peek(), Some(TokenKind::Str(_))) {
                    self.pos += 1; // optional struct tag
                }
                self.expect_semi()?;
            }
            self.expect_semi()?;
            return Ok(Some(TopDecl::Struct { name, fields }));
        }
        let _ = self.parse_type()?;
        self.expect_semi()?;
        Ok(None)
    }

    fn parse_var_or_const_decl(&mut self, is_const: bool) -> Result<Vec<VarSpec>, String> {
        if is_const {
            self.expect_kw(Kw::Const, "'const'")?;
        } else {
            self.expect_kw(Kw::Var, "'var'")?;
        }
        let mut specs = Vec::new();
        if self.eat(&TokenKind::LParen) {
            self.skip_semis();
            while !self.eat(&TokenKind::RParen) {
                specs.push(self.parse_var_spec()?);
                self.expect_semi()?;
            }
        } else {
            specs.push(self.parse_var_spec()?);
        }
        self.expect_semi()?;
        Ok(specs)
    }

    fn parse_var_spec(&mut self) -> Result<VarSpec, String> {
        let line = self.line();
        let mut names = vec![self.expect_ident("variable name")?];
        while self.eat(&TokenKind::Comma) {
            names.push(self.expect_ident("variable name")?);
        }
        let ty = if !matches!(self.peek(), Some(TokenKind::Assign) | Some(TokenKind::Semi) | Some(TokenKind::RParen))
            && self.starts_type()
        {
            Some(self.parse_type()?)
        } else {
            None
        };
        let values = if self.eat(&TokenKind::Assign) {
            self.parse_expr_list(true)?
        } else {
            Vec::new()
        };
        Ok(VarSpec {
            names,
            ty,
            values,
            line,
        })
    }

    fn starts_type(&self) -> bool {
        match self.peek() {
            Some(TokenKind::LBracket)
            | Some(TokenKind::Star)
            | Some(TokenKind::Kw(Kw::Map))
            | Some(TokenKind::Ident(_)) => true,
            _ => false,
        }
    }

    fn parse_type(&mut self) -> Result<TypeExpr, String> {
        let ln = self.line();
        match self.peek().cloned() {
            Some(TokenKind::Star) => {
                self.pos += 1;
                Ok(TypeExpr::Ptr(Box::new(self.parse_type()?)))
            }
            Some(TokenKind::LBracket) => {
                self.pos += 1;
                if self.eat(&TokenKind::RBracket) {
                    Ok(TypeExpr::Slice(Box::new(self.parse_type()?)))
                } else {
                    let len_expr = self.parse_expr(true)?;
                    self.expect(&TokenKind::RBracket, "']'")?;
                    let n = match len_expr.kind {
                        ExprKind::Int(v) if v >= 0 => v as usize,
                        _ => return Err(format!("line {ln}: expected constant array length")),
                    };
                    Ok(TypeExpr::Array(Box::new(self.parse_type()?), n))
                }
            }
            Some(TokenKind::Kw(Kw::Map)) => {
                self.pos += 1;
                self.expect(&TokenKind::LBracket, "'['")?;
                let k = self.parse_type()?;
                self.expect(&TokenKind::RBracket, "']'")?;
                let v = self.parse_type()?;
                Ok(TypeExpr::Map(Box::new(k), Box::new(v)))
            }
            Some(TokenKind::Ident(name)) => {
                self.pos += 1;
                if self.eat(&TokenKind::Dot) {
                    let sub = self.expect_ident("type name")?;
                    Ok(TypeExpr::Named(format!("{name}.{sub}")))
                } else {
                    Ok(TypeExpr::Named(name))
                }
            }
            _ => Err(format!("line {ln}: expected type")),
        }
    }

    fn parse_func_decl(&mut self) -> Result<FuncDecl, String> {
        let line = self.expect_kw(Kw::Func, "'func'")?;
        let mut receiver_type = None;
        let mut receiver_name = None;

        if self.eat(&TokenKind::LParen) {
            let first = self.expect_ident("receiver name or type")?;
            if self.eat(&TokenKind::RParen) {
                receiver_type = Some(first);
            } else {
                receiver_name = Some(first);
                let ty = self.parse_type()?;
                receiver_type = Some(match ty {
                    TypeExpr::Ptr(inner) => match *inner {
                        TypeExpr::Named(n) => n,
                        _ => return Err(format!("line {line}: invalid receiver type")),
                    },
                    TypeExpr::Named(n) => n,
                    _ => return Err(format!("line {line}: invalid receiver type")),
                });
                self.expect(&TokenKind::RParen, "')'")?;
            }
        }

        let name = self.expect_ident("function name")?;
        let params = self.parse_param_list()?;
        let named_returns = self.parse_result_types()?;
        let body = self.parse_block()?;
        self.expect_semi()?;

        Ok(FuncDecl {
            receiver_type,
            receiver_name,
            name,
            params,
            named_returns,
            body,
            line,
        })
    }

    fn parse_param_list(&mut self) -> Result<Vec<Param>, String> {
        self.expect(&TokenKind::LParen, "'('")?;
        let mut out = Vec::new();
        if self.eat(&TokenKind::RParen) {
            return Ok(out);
        }

        #[derive(Clone)]
        struct Group {
            names: Vec<String>,
            ty: Option<TypeExpr>,
            variadic: bool,
        }
        let mut groups: Vec<Group> = Vec::new();

        loop {
            if self.eat(&TokenKind::RParen) {
                break;
            }
            let first = self.expect_ident("parameter name")?;
            let mut names = vec![first];
            while self.eat(&TokenKind::Comma) {
                if self.peek() == Some(&TokenKind::RParen) {
                    break;
                }
                if let Some(TokenKind::Ident(_)) = self.peek() {
                    if matches!(
                        self.peek_n(1),
                        Some(TokenKind::Comma | TokenKind::RParen | TokenKind::Ellipsis)
                    ) || (self.peek_n(1).is_some() && !matches!(self.peek_n(1), Some(TokenKind::Dot)))
                    {
                        names.push(self.expect_ident("parameter name")?);
                    } else {
                        break;
                    }
                } else {
                    break;
                }
            }
            let variadic = self.eat(&TokenKind::Ellipsis);
            let ty = if variadic || !matches!(self.peek(), Some(TokenKind::Comma | TokenKind::RParen)) {
                Some(self.parse_type()?)
            } else {
                None
            };
            groups.push(Group { names, ty, variadic });
            if !self.eat(&TokenKind::Comma) {
                self.expect(&TokenKind::RParen, "')'")?;
                break;
            }
        }

        // Backfill omitted types in `a, b float64` groups
        let mut next_ty: Option<TypeExpr> = None;
        let mut resolved = Vec::with_capacity(groups.len());
        for g in groups.into_iter().rev() {
            if let Some(t) = g.ty {
                next_ty = Some(t.clone());
                resolved.push((g.names, t, g.variadic));
            } else if let Some(t) = next_ty.clone() {
                resolved.push((g.names, t, g.variadic));
            } else {
                return Err(format!("line {}: missing parameter type", self.line()));
            }
        }
        resolved.reverse();
        for (names, ty, variadic) in resolved {
            for (idx, name) in names.iter().enumerate() {
                out.push(Param {
                    name: name.clone(),
                    ty: ty.clone(),
                    variadic: variadic && idx + 1 == names.len(),
                });
            }
        }
        Ok(out)
    }

    fn parse_result_types(&mut self) -> Result<Vec<(String, TypeExpr)>, String> {
        if matches!(self.peek(), Some(TokenKind::LBrace)) {
            return Ok(Vec::new());
        }
        if self.eat(&TokenKind::LParen) {
            let mut res = Vec::new();
            let mut idx = 0usize;
            while !self.eat(&TokenKind::RParen) {
                let mut name = String::new();
                if let Some(TokenKind::Ident(n)) = self.peek().cloned() {
                    if !matches!(self.peek_n(1), Some(TokenKind::Comma | TokenKind::RParen | TokenKind::Dot)) {
                        name = n;
                        self.pos += 1;
                    }
                }
                let ty = self.parse_type()?;
                res.push((if name.is_empty() { format!("_ret{idx}") } else { name }, ty));
                idx += 1;
                if !self.eat(&TokenKind::Comma) {
                    self.expect(&TokenKind::RParen, "')'")?;
                    break;
                }
            }
            return Ok(res);
        }
        let ty = self.parse_type()?;
        Ok(vec![("_ret0".to_string(), ty)])
    }

    fn parse_block(&mut self) -> Result<Vec<Stmt>, String> {
        self.expect(&TokenKind::LBrace, "'{'")?;
        self.skip_semis();
        let mut stmts = Vec::new();
        while !self.eat(&TokenKind::RBrace) {
            if self.at_eof() {
                return Err(format!("line {}: unterminated block '{{'", self.line()));
            }
            stmts.push(self.parse_stmt()?);
            self.skip_semis();
        }
        Ok(stmts)
    }

    fn parse_stmt(&mut self) -> Result<Stmt, String> {
        let line = self.line();
        match self.peek() {
            Some(TokenKind::LBrace) => {
                let b = self.parse_block()?;
                self.expect_semi()?;
                Ok(Stmt {
                    line,
                    kind: StmtKind::Block(b),
                })
            }
            Some(TokenKind::Kw(Kw::Var)) => {
                let specs = self.parse_var_or_const_decl(false)?;
                Ok(Stmt {
                    line,
                    kind: StmtKind::Var(specs),
                })
            }
            Some(TokenKind::Kw(Kw::Const)) => {
                let specs = self.parse_var_or_const_decl(true)?;
                Ok(Stmt {
                    line,
                    kind: StmtKind::Const(specs),
                })
            }
            Some(TokenKind::Kw(Kw::If)) => self.parse_if(),
            Some(TokenKind::Kw(Kw::For)) => self.parse_for(),
            Some(TokenKind::Kw(Kw::Switch)) => self.parse_switch(),
            Some(TokenKind::Kw(Kw::Return)) => {
                self.pos += 1;
                let values = if matches!(
                    self.peek(),
                    Some(TokenKind::Semi | TokenKind::RBrace) | None
                ) {
                    Vec::new()
                } else {
                    self.parse_expr_list(true)?
                };
                self.expect_semi()?;
                Ok(Stmt {
                    line,
                    kind: StmtKind::Return(values),
                })
            }
            Some(TokenKind::Kw(Kw::Break)) => {
                self.pos += 1;
                self.expect_semi()?;
                Ok(Stmt {
                    line,
                    kind: StmtKind::Break,
                })
            }
            Some(TokenKind::Kw(Kw::Continue)) => {
                self.pos += 1;
                self.expect_semi()?;
                Ok(Stmt {
                    line,
                    kind: StmtKind::Continue,
                })
            }
            _ => {
                let s = self.parse_simple_stmt(true)?;
                self.expect_semi()?;
                Ok(s)
            }
        }
    }

    fn parse_simple_stmt(&mut self, allow_composite: bool) -> Result<Stmt, String> {
        let line = self.line();
        let lhs = self.parse_expr_list(allow_composite)?;
        match self.peek().cloned() {
            Some(TokenKind::ColonAssign) => {
                self.pos += 1;
                let names = exprs_to_names(&lhs, line)?;
                let values = self.parse_expr_list(allow_composite)?;
                Ok(Stmt {
                    line,
                    kind: StmtKind::ShortDecl { names, values },
                })
            }
            Some(TokenKind::Assign) => {
                self.pos += 1;
                let values = self.parse_expr_list(allow_composite)?;
                Ok(Stmt {
                    line,
                    kind: StmtKind::Assign {
                        targets: lhs,
                        values,
                    },
                })
            }
            Some(
                op @ (TokenKind::PlusEq
                | TokenKind::MinusEq
                | TokenKind::StarEq
                | TokenKind::SlashEq
                | TokenKind::PercentEq
                | TokenKind::AmpEq
                | TokenKind::PipeEq
                | TokenKind::CaretEq
                | TokenKind::ShlEq
                | TokenKind::ShrEq),
            ) => {
                if lhs.len() != 1 {
                    return Err(format!("line {line}: augmented assignment expects single lhs"));
                }
                self.pos += 1;
                let val = self.parse_expr(allow_composite)?;
                let bin_op = match op {
                    TokenKind::PlusEq => BinOp::Add,
                    TokenKind::MinusEq => BinOp::Sub,
                    TokenKind::StarEq => BinOp::Mul,
                    TokenKind::SlashEq => BinOp::Div,
                    TokenKind::PercentEq => BinOp::Mod,
                    TokenKind::AmpEq => BinOp::BitAnd,
                    TokenKind::PipeEq => BinOp::BitOr,
                    TokenKind::CaretEq => BinOp::BitXor,
                    TokenKind::ShlEq => BinOp::Shl,
                    TokenKind::ShrEq => BinOp::Shr,
                    _ => unreachable!(),
                };
                Ok(Stmt {
                    line,
                    kind: StmtKind::AugAssign {
                        target: lhs.into_iter().next().unwrap(),
                        op: bin_op,
                        value: val,
                    },
                })
            }
            Some(TokenKind::PlusPlus) => {
                if lhs.len() != 1 {
                    return Err(format!("line {line}: '++' expects single operand"));
                }
                self.pos += 1;
                Ok(Stmt {
                    line,
                    kind: StmtKind::IncDec {
                        target: lhs.into_iter().next().unwrap(),
                        inc: true,
                    },
                })
            }
            Some(TokenKind::MinusMinus) => {
                if lhs.len() != 1 {
                    return Err(format!("line {line}: '--' expects single operand"));
                }
                self.pos += 1;
                Ok(Stmt {
                    line,
                    kind: StmtKind::IncDec {
                        target: lhs.into_iter().next().unwrap(),
                        inc: false,
                    },
                })
            }
            _ => {
                if lhs.len() != 1 {
                    return Err(format!("line {line}: unexpected expression list"));
                }
                Ok(Stmt {
                    line,
                    kind: StmtKind::Expr(lhs.into_iter().next().unwrap()),
                })
            }
        }
    }

    fn parse_if(&mut self) -> Result<Stmt, String> {
        let line = self.expect_kw(Kw::If, "'if'")?;
        let first = self.parse_simple_stmt(false)?;
        let (init, cond) = if self.eat(&TokenKind::Semi) {
            (Some(Box::new(first)), self.parse_expr(false)?)
        } else {
            match first.kind {
                StmtKind::Expr(e) => (None, e),
                _ => return Err(format!("line {line}: expected condition expression in if")),
            }
        };
        let then_body = self.parse_block()?;
        let else_body = if self.eat(&TokenKind::Kw(Kw::Else)) {
            if matches!(self.peek(), Some(TokenKind::Kw(Kw::If))) {
                vec![self.parse_if()?]
            } else {
                let b = self.parse_block()?;
                self.expect_semi()?;
                b
            }
        } else {
            self.expect_semi()?;
            Vec::new()
        };
        Ok(Stmt {
            line,
            kind: StmtKind::If {
                init,
                cond,
                then_body,
                else_body,
            },
        })
    }

    fn parse_for(&mut self) -> Result<Stmt, String> {
        let line = self.expect_kw(Kw::For, "'for'")?;
        if matches!(self.peek(), Some(TokenKind::LBrace)) {
            let body = self.parse_block()?;
            self.expect_semi()?;
            return Ok(Stmt {
                line,
                kind: StmtKind::For {
                    init: None,
                    cond: None,
                    post: None,
                    body,
                },
            });
        }
        if self.eat(&TokenKind::Kw(Kw::Range)) {
            let iter = self.parse_expr(false)?;
            let body = self.parse_block()?;
            self.expect_semi()?;
            return Ok(Stmt {
                line,
                kind: StmtKind::ForRange {
                    key: None,
                    val: None,
                    assign_existing: false,
                    iter,
                    body,
                },
            });
        }

        // Check for `for k := range ...` / `for k, v := range ...` / `for k, v = range ...`
        let save = self.pos;
        if let Ok(lhs) = self.parse_expr_list(false) {
            let is_colon = self.eat(&TokenKind::ColonAssign);
            let is_eq = !is_colon && self.eat(&TokenKind::Assign);
            if (is_colon || is_eq) && self.eat(&TokenKind::Kw(Kw::Range)) {
                let names = exprs_to_names(&lhs, line)?;
                if names.len() > 2 {
                    return Err(format!("line {line}: range supports at most 2 variables"));
                }
                let iter = self.parse_expr(false)?;
                let body = self.parse_block()?;
                self.expect_semi()?;
                return Ok(Stmt {
                    line,
                    kind: StmtKind::ForRange {
                        key: names.first().cloned(),
                        val: names.get(1).cloned(),
                        assign_existing: is_eq,
                        iter,
                        body,
                    },
                });
            }
        }
        self.pos = save;

        let init = if self.eat(&TokenKind::Semi) {
            None
        } else {
            let s = self.parse_simple_stmt(false)?;
            if !self.eat(&TokenKind::Semi) {
                let cond = match s.kind {
                    StmtKind::Expr(e) => e,
                    _ => return Err(format!("line {line}: expected ';' or condition in for")),
                };
                let body = self.parse_block()?;
                self.expect_semi()?;
                return Ok(Stmt {
                    line,
                    kind: StmtKind::For {
                        init: None,
                        cond: Some(cond),
                        post: None,
                        body,
                    },
                });
            }
            Some(Box::new(s))
        };

        let cond = if self.eat(&TokenKind::Semi) {
            None
        } else {
            let c = self.parse_expr(false)?;
            self.expect(&TokenKind::Semi, "';'")?;
            Some(c)
        };

        let post = if matches!(self.peek(), Some(TokenKind::LBrace)) {
            None
        } else {
            Some(Box::new(self.parse_simple_stmt(false)?))
        };

        let body = self.parse_block()?;
        self.expect_semi()?;
        Ok(Stmt {
            line,
            kind: StmtKind::For {
                init,
                cond,
                post,
                body,
            },
        })
    }

    fn parse_switch(&mut self) -> Result<Stmt, String> {
        let line = self.expect_kw(Kw::Switch, "'switch'")?;
        let mut init = None;
        let mut tag = None;
        if !matches!(self.peek(), Some(TokenKind::LBrace)) {
            if self.eat(&TokenKind::Semi) {
                if !matches!(self.peek(), Some(TokenKind::LBrace)) {
                    tag = Some(self.parse_expr(false)?);
                }
            } else {
                let first = self.parse_simple_stmt(false)?;
                if self.eat(&TokenKind::Semi) {
                    init = Some(Box::new(first));
                    if !matches!(self.peek(), Some(TokenKind::LBrace)) {
                        tag = Some(self.parse_expr(false)?);
                    }
                } else {
                    match first.kind {
                        StmtKind::Expr(e) => tag = Some(e),
                        _ => return Err(format!("line {line}: invalid switch expression")),
                    }
                }
            }
        }

        self.expect(&TokenKind::LBrace, "'{'")?;
        self.skip_semis();
        let mut cases = Vec::new();
        let mut default_body = None;

        while !self.eat(&TokenKind::RBrace) {
            if self.eat(&TokenKind::Kw(Kw::Case)) {
                let exprs = self.parse_expr_list(true)?;
                self.expect(&TokenKind::Colon, "':'")?;
                self.skip_semis();
                let mut body = Vec::new();
                while !matches!(
                    self.peek(),
                    Some(TokenKind::Kw(Kw::Case | Kw::Default) | TokenKind::RBrace) | None
                ) {
                    body.push(self.parse_stmt()?);
                    self.skip_semis();
                }
                cases.push((exprs, body));
            } else if self.eat(&TokenKind::Kw(Kw::Default)) {
                self.expect(&TokenKind::Colon, "':'")?;
                self.skip_semis();
                let mut body = Vec::new();
                while !matches!(
                    self.peek(),
                    Some(TokenKind::Kw(Kw::Case | Kw::Default) | TokenKind::RBrace) | None
                ) {
                    body.push(self.parse_stmt()?);
                    self.skip_semis();
                }
                default_body = Some(body);
            } else {
                return Err(format!("line {}: expected 'case' or 'default'", self.line()));
            }
        }
        self.expect_semi()?;

        Ok(Stmt {
            line,
            kind: StmtKind::Switch {
                init,
                tag,
                cases,
                default_body,
            },
        })
    }

    fn parse_expr_list(&mut self, allow_composite: bool) -> Result<Vec<Expr>, String> {
        let mut out = vec![self.parse_expr(allow_composite)?];
        while self.eat(&TokenKind::Comma) {
            out.push(self.parse_expr(allow_composite)?);
        }
        Ok(out)
    }

    fn parse_expr(&mut self, allow_composite: bool) -> Result<Expr, String> {
        self.parse_binop(1, allow_composite)
    }

    fn parse_binop(&mut self, min_prec: u8, allow_composite: bool) -> Result<Expr, String> {
        let mut lhs = self.parse_unary(allow_composite)?;
        loop {
            let Some((op, prec)) = self.peek().and_then(binop_prec) else {
                break;
            };
            if prec < min_prec {
                break;
            }
            let line = self.line();
            self.pos += 1;
            let rhs = self.parse_binop(prec + 1, allow_composite)?;
            lhs = Expr {
                line,
                kind: ExprKind::Binary {
                    op,
                    lhs: Box::new(lhs),
                    rhs: Box::new(rhs),
                },
            };
        }
        Ok(lhs)
    }

    fn parse_unary(&mut self, allow_composite: bool) -> Result<Expr, String> {
        let line = self.line();
        let op = match self.peek() {
            Some(TokenKind::Minus) => Some(UnOp::Neg),
            Some(TokenKind::Plus) => Some(UnOp::Pos),
            Some(TokenKind::Bang) => Some(UnOp::Not),
            Some(TokenKind::Caret) => Some(UnOp::BitNot),
            Some(TokenKind::Amp) => Some(UnOp::Addr),
            Some(TokenKind::Star) => Some(UnOp::Deref),
            _ => None,
        };
        if let Some(op) = op {
            self.pos += 1;
            let rhs = self.parse_unary(allow_composite)?;
            return Ok(Expr {
                line,
                kind: ExprKind::Unary {
                    op,
                    rhs: Box::new(rhs),
                },
            });
        }
        self.parse_postfix(allow_composite)
    }

    fn parse_postfix(&mut self, allow_composite: bool) -> Result<Expr, String> {
        let mut expr = self.parse_primary(allow_composite)?;
        loop {
            let line = self.line();
            if self.eat(&TokenKind::Dot) {
                let name = self.expect_ident("field or method name")?;
                expr = Expr {
                    line,
                    kind: ExprKind::Field {
                        obj: Box::new(expr),
                        name,
                    },
                };
            } else if self.eat(&TokenKind::LBracket) {
                if self.eat(&TokenKind::Colon) {
                    let hi = if self.eat(&TokenKind::RBracket) {
                        None
                    } else {
                        let e = self.parse_expr(true)?;
                        self.expect(&TokenKind::RBracket, "']'")?;
                        Some(Box::new(e))
                    };
                    expr = Expr {
                        line,
                        kind: ExprKind::Slice {
                            obj: Box::new(expr),
                            lo: None,
                            hi,
                        },
                    };
                } else {
                    let idx = self.parse_expr(true)?;
                    if self.eat(&TokenKind::Colon) {
                        let hi = if self.eat(&TokenKind::RBracket) {
                            None
                        } else {
                            let e = self.parse_expr(true)?;
                            self.expect(&TokenKind::RBracket, "']'")?;
                            Some(Box::new(e))
                        };
                        expr = Expr {
                            line,
                            kind: ExprKind::Slice {
                                obj: Box::new(expr),
                                lo: Some(Box::new(idx)),
                                hi,
                            },
                        };
                    } else {
                        self.expect(&TokenKind::RBracket, "']'")?;
                        expr = Expr {
                            line,
                            kind: ExprKind::Index {
                                obj: Box::new(expr),
                                idx: Box::new(idx),
                            },
                        };
                    }
                }
            } else if self.eat(&TokenKind::LParen) {
                let is_make = matches!(&expr.kind, ExprKind::Ident(n) if n == "make");
                let mut args = Vec::new();
                if !self.eat(&TokenKind::RParen) {
                    if is_make {
                        let ty = self.parse_type()?;
                        args.push(Expr {
                            line,
                            kind: ExprKind::TypeArg(ty),
                        });
                        if self.eat(&TokenKind::Comma) {
                            while !matches!(self.peek(), Some(TokenKind::RParen)) {
                                args.push(self.parse_expr(true)?);
                                if !self.eat(&TokenKind::Comma) {
                                    break;
                                }
                            }
                        }
                        self.expect(&TokenKind::RParen, "')'")?;
                    } else {
                        loop {
                            if self.eat(&TokenKind::RParen) {
                                break;
                            }
                            args.push(self.parse_expr(true)?);
                            let _ = self.eat(&TokenKind::Ellipsis);
                            if !self.eat(&TokenKind::Comma) {
                                self.expect(&TokenKind::RParen, "')'")?;
                                break;
                            }
                        }
                    }
                }
                expr = Expr {
                    line,
                    kind: ExprKind::Call {
                        callee: Box::new(expr),
                        args,
                    },
                };
            } else if allow_composite && matches!(self.peek(), Some(TokenKind::LBrace)) {
                if let Some(ty) = expr_to_type(&expr) {
                    let elems = self.parse_composite_body()?;
                    expr = Expr {
                        line,
                        kind: ExprKind::CompositeLit {
                            ty: Some(ty),
                            elems,
                        },
                    };
                } else {
                    break;
                }
            } else {
                break;
            }
        }
        Ok(expr)
    }

    fn parse_primary(&mut self, _allow_composite: bool) -> Result<Expr, String> {
        let line = self.line();
        match self.peek().cloned() {
            Some(TokenKind::Int(v)) => {
                self.pos += 1;
                Ok(Expr {
                    line,
                    kind: ExprKind::Int(v),
                })
            }
            Some(TokenKind::Float(v)) => {
                self.pos += 1;
                Ok(Expr {
                    line,
                    kind: ExprKind::Float(v),
                })
            }
            Some(TokenKind::Str(s)) => {
                self.pos += 1;
                Ok(Expr {
                    line,
                    kind: ExprKind::Str(s),
                })
            }
            Some(TokenKind::Kw(Kw::True)) => {
                self.pos += 1;
                Ok(Expr {
                    line,
                    kind: ExprKind::Bool(true),
                })
            }
            Some(TokenKind::Kw(Kw::False)) => {
                self.pos += 1;
                Ok(Expr {
                    line,
                    kind: ExprKind::Bool(false),
                })
            }
            Some(TokenKind::Kw(Kw::Nil)) => {
                self.pos += 1;
                Ok(Expr {
                    line,
                    kind: ExprKind::Nil,
                })
            }
            Some(TokenKind::Kw(Kw::Iota)) => {
                self.pos += 1;
                Ok(Expr {
                    line,
                    kind: ExprKind::Iota,
                })
            }
            Some(TokenKind::Ident(s)) => {
                self.pos += 1;
                Ok(Expr {
                    line,
                    kind: ExprKind::Ident(s),
                })
            }
            Some(TokenKind::LParen) => {
                self.pos += 1;
                let e = self.parse_expr(true)?;
                self.expect(&TokenKind::RParen, "')'")?;
                Ok(e)
            }
            Some(TokenKind::LBracket) | Some(TokenKind::Kw(Kw::Map)) => {
                let ty = self.parse_type()?;
                let elems = self.parse_composite_body()?;
                Ok(Expr {
                    line,
                    kind: ExprKind::CompositeLit {
                        ty: Some(ty),
                        elems,
                    },
                })
            }
            Some(TokenKind::LBrace) => {
                let elems = self.parse_composite_body()?;
                Ok(Expr {
                    line,
                    kind: ExprKind::CompositeLit { ty: None, elems },
                })
            }
            other => Err(format!("line {line}: unexpected expression token {:?}", other)),
        }
    }

    fn parse_composite_body(&mut self) -> Result<Vec<CompElem>, String> {
        self.expect(&TokenKind::LBrace, "'{'")?;
        self.skip_semis();
        let mut elems = Vec::new();
        while !self.eat(&TokenKind::RBrace) {
            let first = self.parse_expr(true)?;
            if self.eat(&TokenKind::Colon) {
                let val = self.parse_expr(true)?;
                elems.push(CompElem {
                    key: Some(first),
                    val,
                });
            } else {
                elems.push(CompElem {
                    key: None,
                    val: first,
                });
            }
            self.skip_semis();
            if !self.eat(&TokenKind::Comma) {
                self.skip_semis();
                self.expect(&TokenKind::RBrace, "'}'")?;
                break;
            }
            self.skip_semis();
        }
        Ok(elems)
    }
}

fn expr_to_type(expr: &Expr) -> Option<TypeExpr> {
    match &expr.kind {
        ExprKind::Ident(n) => Some(TypeExpr::Named(n.clone())),
        ExprKind::Field { obj, name } => match &obj.kind {
            ExprKind::Ident(pkg) => Some(TypeExpr::Named(format!("{pkg}.{name}"))),
            _ => None,
        },
        _ => None,
    }
}

fn exprs_to_names(exprs: &[Expr], line: usize) -> Result<Vec<String>, String> {
    let mut names = Vec::with_capacity(exprs.len());
    for e in exprs {
        match &e.kind {
            ExprKind::Ident(s) => names.push(s.clone()),
            _ => return Err(format!("line {line}: expected identifier on left side of ':='")),
        }
    }
    Ok(names)
}

fn binop_prec(kind: &TokenKind) -> Option<(BinOp, u8)> {
    match kind {
        TokenKind::OrOr => Some((BinOp::Or, 1)),
        TokenKind::AndAnd => Some((BinOp::And, 2)),
        TokenKind::EqEq => Some((BinOp::Eq, 3)),
        TokenKind::NotEq => Some((BinOp::Ne, 3)),
        TokenKind::Lt => Some((BinOp::Lt, 3)),
        TokenKind::Le => Some((BinOp::Le, 3)),
        TokenKind::Gt => Some((BinOp::Gt, 3)),
        TokenKind::Ge => Some((BinOp::Ge, 3)),
        TokenKind::Plus => Some((BinOp::Add, 4)),
        TokenKind::Minus => Some((BinOp::Sub, 4)),
        TokenKind::Pipe => Some((BinOp::BitOr, 4)),
        TokenKind::Caret => Some((BinOp::BitXor, 4)),
        TokenKind::Star => Some((BinOp::Mul, 5)),
        TokenKind::Slash => Some((BinOp::Div, 5)),
        TokenKind::Percent => Some((BinOp::Mod, 5)),
        TokenKind::Shl => Some((BinOp::Shl, 5)),
        TokenKind::Shr => Some((BinOp::Shr, 5)),
        TokenKind::Amp => Some((BinOp::BitAnd, 5)),
        TokenKind::AmpCaret => Some((BinOp::BitClear, 5)),
        _ => None,
    }
}

pub fn parse_program(tokens: &[Token]) -> Result<Program, String> {
    Parser::new(tokens).parse_program()
}
