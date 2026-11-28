use crate::abi;
use crate::parser::{BinOp, Expr, ExprKind, FieldDecl, FuncDecl, Program, Stmt, StmtKind, TopDecl, TypeExpr, UnOp, VarSpec};
use std::cell::RefCell;
use std::collections::BTreeMap;
use std::rc::Rc;

#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum MapKey {
    Int(i64),
    Str(String),
    Bool(bool),
}

#[derive(Clone)]
pub enum Value {
    Nil,
    Bool(bool),
    Int(i64),
    Float(f64),
    Str(String),
    Slice(Rc<RefCell<SliceData>>),
    Map(Rc<RefCell<MapData>>),
    Struct(String, Rc<RefCell<BTreeMap<String, Value>>>),
    Multi(Vec<Value>),
    Pkg(&'static str),
    Func(Rc<FuncDecl>),
    Method(Rc<FuncDecl>, Rc<RefCell<BTreeMap<String, Value>>>, String),
    Builtin(&'static str),
    PkgFn(&'static str, &'static str),
}

#[derive(Clone)]
pub struct SliceData {
    pub items: Vec<Value>,
    pub elem_ty: Option<TypeExpr>,
}

#[derive(Clone)]
pub struct MapData {
    pub entries: BTreeMap<MapKey, Value>,
    pub val_ty: TypeExpr,
}

impl Value {
    fn as_bool(&self, line: usize) -> Result<bool, String> {
        match self {
            Value::Bool(b) => Ok(*b),
            _ => Err(format!("line {line}: expected bool")),
        }
    }

    fn as_i64(&self, line: usize) -> Result<i64, String> {
        match self {
            Value::Int(v) => Ok(*v),
            Value::Float(v) => Ok(*v as i64),
            _ => Err(format!("line {line}: expected integer")),
        }
    }

    fn as_f64(&self, line: usize) -> Result<f64, String> {
        match self {
            Value::Float(v) => Ok(*v),
            Value::Int(v) => Ok(*v as f64),
            _ => Err(format!("line {line}: expected number")),
        }
    }

    fn as_str(&self, line: usize) -> Result<String, String> {
        match self {
            Value::Str(s) => Ok(s.clone()),
            _ => Err(format!("line {line}: expected string")),
        }
    }

    fn as_map_key(&self, line: usize) -> Result<MapKey, String> {
        match self {
            Value::Int(v) => Ok(MapKey::Int(*v)),
            Value::Str(s) => Ok(MapKey::Str(s.clone())),
            Value::Bool(b) => Ok(MapKey::Bool(*b)),
            _ => Err(format!("line {line}: unsupported map key type")),
        }
    }

    fn display(&self) -> String {
        match self {
            Value::Nil => "<nil>".to_string(),
            Value::Bool(b) => if *b { "true" } else { "false" }.to_string(),
            Value::Int(v) => v.to_string(),
            Value::Float(v) => format!("{v}"),
            Value::Str(s) => s.clone(),
            Value::Slice(s) => {
                let b = s.borrow();
                let parts: Vec<String> = b.items.iter().map(|x| x.display()).collect();
                format!("[{}]", parts.join(" "))
            }
            Value::Map(m) => format!("map[len={}]", m.borrow().entries.len()),
            Value::Struct(name, f) => {
                let b = f.borrow();
                let parts: Vec<String> = b.iter().map(|(k, v)| format!("{k}:{}", v.display())).collect();
                format!("{name}{{{}}}", parts.join(" "))
            }
            Value::Multi(xs) => {
                let parts: Vec<String> = xs.iter().map(|x| x.display()).collect();
                parts.join(", ")
            }
            Value::Pkg(p) => format!("<pkg {p}>"),
            Value::Func(f) => format!("<func {}>", f.name),
            Value::Method(f, _, _) => format!("<method {}>", f.name),
            Value::Builtin(b) => format!("<builtin {b}>"),
            Value::PkgFn(p, f) => format!("<{p}.{f}>"),
        }
    }

    fn eq_val(&self, other: &Value) -> bool {
        match (self, other) {
            (Value::Nil, Value::Nil) => true,
            (Value::Nil, Value::Slice(_)) | (Value::Slice(_), Value::Nil) => false,
            (Value::Nil, Value::Map(_)) | (Value::Map(_), Value::Nil) => false,
            (Value::Bool(a), Value::Bool(b)) => a == b,
            (Value::Int(a), Value::Int(b)) => a == b,
            (Value::Int(a), Value::Float(b)) => (*a as f64) == *b,
            (Value::Float(a), Value::Int(b)) => *a == (*b as f64),
            (Value::Float(a), Value::Float(b)) => a == b,
            (Value::Str(a), Value::Str(b)) => a == b,
            _ => false,
        }
    }

    fn clone_go_value(&self) -> Value {
        match self {
            Value::Struct(name, fields) => Value::Struct(
                name.clone(),
                Rc::new(RefCell::new(fields.borrow().clone())),
            ),
            other => other.clone(),
        }
    }
}

enum Flow {
    None,
    Return(Vec<Value>),
    Break,
    Continue,
}

struct Scope {
    frames: Vec<BTreeMap<String, Value>>,
}

impl Scope {
    fn new() -> Self {
        Self {
            frames: vec![BTreeMap::new()],
        }
    }

    fn push(&mut self) {
        self.frames.push(BTreeMap::new());
    }

    fn pop(&mut self) {
        self.frames.pop();
    }

    fn get(&self, name: &str) -> Option<Value> {
        for frame in self.frames.iter().rev() {
            if let Some(v) = frame.get(name) {
                return Some(v.clone());
            }
        }
        None
    }

    fn define(&mut self, name: &str, val: Value) {
        if let Some(top) = self.frames.last_mut() {
            top.insert(name.to_string(), val);
        }
    }

    fn assign(&mut self, name: &str, val: Value) -> bool {
        for frame in self.frames.iter_mut().rev() {
            if let Some(slot) = frame.get_mut(name) {
                *slot = val;
                return true;
            }
        }
        false
    }
}

pub struct Vm {
    globals: BTreeMap<String, Value>,
    structs: BTreeMap<String, Vec<FieldDecl>>,
    methods: BTreeMap<(String, String), Rc<FuncDecl>>,
    iota_val: i64,
}

impl Vm {
    pub fn new() -> Self {
        let mut globals = BTreeMap::new();
        for pkg in ["tf", "math", "fmt", "strings"] {
            globals.insert(pkg.to_string(), Value::Pkg(pkg));
        }
        for b in [
            "len", "append", "make", "delete", "min", "max", "clear", "int", "int8", "int16", "int32", "int64",
            "uint", "uint8", "uint16", "uint32", "uint64", "byte", "rune", "float32", "float64", "string", "bool",
        ] {
            globals.insert(b.to_string(), Value::Builtin(b));
        }
        Self {
            globals,
            structs: BTreeMap::new(),
            methods: BTreeMap::new(),
            iota_val: 0,
        }
    }

    pub fn load_program(&mut self, prog: &Program) -> Result<(), String> {
        for decl in &prog.decls {
            match decl {
                TopDecl::Struct { name, fields } => {
                    self.structs.insert(name.clone(), fields.clone());
                }
                TopDecl::Func(f) => {
                    if let Some(recv) = &f.receiver_type {
                        self.methods
                            .insert((recv.clone(), f.name.clone()), Rc::new(f.clone()));
                    } else {
                        self.globals
                            .insert(f.name.clone(), Value::Func(Rc::new(f.clone())));
                    }
                }
                _ => {}
            }
        }
        for decl in &prog.decls {
            match decl {
                TopDecl::Const(specs) => self.exec_const_specs(specs, None)?,
                TopDecl::Var(specs) => self.exec_var_specs(specs, None)?,
                _ => {}
            }
        }
        Ok(())
    }

    pub fn has_func(&self, name: &str) -> bool {
        matches!(self.globals.get(name), Some(Value::Func(_)))
    }

    pub fn call_named(&mut self, name: &str, args: Vec<Value>) -> Result<Value, String> {
        let func = match self.globals.get(name) {
            Some(Value::Func(f)) => f.clone(),
            _ => return Err(format!("missing Go function '{name}'")),
        };
        let call_args = if func.params.is_empty() { Vec::new() } else { args };
        self.call_func(&func, None, call_args, func.line)
    }

    fn zero_value(&self, ty: &TypeExpr) -> Value {
        match ty {
            TypeExpr::Named(n) => match n.as_str() {
                "int" | "int8" | "int16" | "int32" | "int64" | "uint" | "uint8" | "uint16" | "uint32" | "uint64"
                | "byte" | "rune" => Value::Int(0),
                "float32" | "float64" => Value::Float(0.0),
                "bool" => Value::Bool(false),
                "string" => Value::Str(String::new()),
                other => {
                    if let Some(fields) = self.structs.get(other) {
                        let mut map = BTreeMap::new();
                        for f in fields {
                            map.insert(f.name.clone(), self.zero_value(&f.ty));
                        }
                        Value::Struct(other.to_string(), Rc::new(RefCell::new(map)))
                    } else {
                        Value::Nil
                    }
                }
            },
            TypeExpr::Slice(elem) => Value::Slice(Rc::new(RefCell::new(SliceData {
                items: Vec::new(),
                elem_ty: Some((**elem).clone()),
            }))),
            TypeExpr::Array(elem, len) => Value::Slice(Rc::new(RefCell::new(SliceData {
                items: vec![self.zero_value(elem); *len],
                elem_ty: Some((**elem).clone()),
            }))),
            TypeExpr::Map(_, val_ty) => Value::Map(Rc::new(RefCell::new(MapData {
                entries: BTreeMap::new(),
                val_ty: (**val_ty).clone(),
            }))),
            TypeExpr::Ptr(_) => Value::Nil,
        }
    }

    fn coerce_to_type(&self, val: Value, ty: &TypeExpr, line: usize) -> Result<Value, String> {
        match ty {
            TypeExpr::Named(n) => match n.as_str() {
                "float32" | "float64" => Ok(Value::Float(val.as_f64(line)?)),
                "int" | "int8" | "int16" | "int32" | "int64" | "uint" | "uint8" | "uint16" | "uint32" | "uint64"
                | "byte" | "rune" => Ok(Value::Int(val.as_i64(line)?)),
                _ => Ok(val),
            },
            _ => Ok(val),
        }
    }

    fn exec_const_specs(&mut self, specs: &[VarSpec], mut scope: Option<&mut Scope>) -> Result<(), String> {
        let mut prev_values: Vec<Expr> = Vec::new();
        let mut prev_ty: Option<TypeExpr> = None;
        for (idx, spec) in specs.iter().enumerate() {
            self.iota_val = idx as i64;
            let rhs_exprs = if spec.values.is_empty() {
                prev_values.clone()
            } else {
                prev_values = spec.values.clone();
                prev_ty = spec.ty.clone();
                spec.values.clone()
            };
            let ty = spec.ty.as_ref().or(prev_ty.as_ref());
            let vals = self.eval_rhs_values(&rhs_exprs, spec.names.len(), scope.as_deref())?;
            for (name, v) in spec.names.iter().zip(vals.into_iter()) {
                let coerced = if let Some(t) = ty {
                    self.coerce_to_type(v, t, spec.line)?
                } else {
                    v
                };
                if name != "_" {
                    self.define_var(name, coerced, scope.as_deref_mut());
                }
            }
        }
        self.iota_val = 0;
        Ok(())
    }

    fn exec_var_specs(&mut self, specs: &[VarSpec], mut scope: Option<&mut Scope>) -> Result<(), String> {
        for spec in specs {
            if spec.values.is_empty() {
                let ty = spec
                    .ty
                    .as_ref()
                    .ok_or_else(|| format!("line {}: var declaration missing type or initializer", spec.line))?;
                for name in &spec.names {
                    if name != "_" {
                        self.define_var(name, self.zero_value(ty), scope.as_deref_mut());
                    }
                }
            } else {
                let vals = self.eval_rhs_values(&spec.values, spec.names.len(), scope.as_deref())?;
                for (name, v) in spec.names.iter().zip(vals.into_iter()) {
                    let coerced = if let Some(t) = &spec.ty {
                        self.coerce_to_type(v, t, spec.line)?
                    } else {
                        v.clone_go_value()
                    };
                    if name != "_" {
                        self.define_var(name, coerced, scope.as_deref_mut());
                    }
                }
            }
        }
        Ok(())
    }

    fn define_var(&mut self, name: &str, val: Value, scope: Option<&mut Scope>) {
        if let Some(sc) = scope {
            sc.define(name, val);
        } else {
            self.globals.insert(name.to_string(), val);
        }
    }

    fn get_var(&self, name: &str, scope: Option<&Scope>, line: usize) -> Result<Value, String> {
        if let Some(sc) = scope {
            if let Some(v) = sc.get(name) {
                return Ok(v);
            }
        }
        self.globals
            .get(name)
            .cloned()
            .ok_or_else(|| format!("line {line}: undefined identifier '{name}'"))
    }

    fn set_var(&mut self, name: &str, val: Value, scope: Option<&mut Scope>, line: usize) -> Result<(), String> {
        if let Some(sc) = scope {
            if sc.assign(name, val.clone()) {
                return Ok(());
            }
        }
        if let Some(slot) = self.globals.get_mut(name) {
            *slot = val;
            return Ok(());
        }
        Err(format!("line {line}: undefined variable '{name}'"))
    }

    fn exec_block(&mut self, stmts: &[Stmt], scope: &mut Scope) -> Result<Flow, String> {
        scope.push();
        let res = self.exec_stmts_in_current_frame(stmts, scope);
        scope.pop();
        res
    }

    fn exec_stmts_in_current_frame(&mut self, stmts: &[Stmt], scope: &mut Scope) -> Result<Flow, String> {
        for stmt in stmts {
            let flow = self.exec_stmt(stmt, scope)?;
            if !matches!(flow, Flow::None) {
                return Ok(flow);
            }
        }
        Ok(Flow::None)
    }

    fn exec_stmt(&mut self, stmt: &Stmt, scope: &mut Scope) -> Result<Flow, String> {
        let line = stmt.line;
        match &stmt.kind {
            StmtKind::Block(b) => self.exec_block(b, scope),
            StmtKind::Var(specs) => {
                self.exec_var_specs(specs, Some(scope))?;
                Ok(Flow::None)
            }
            StmtKind::Const(specs) => {
                self.exec_const_specs(specs, Some(scope))?;
                Ok(Flow::None)
            }
            StmtKind::ShortDecl { names, values } => {
                let vals = self.eval_rhs_values(values, names.len(), Some(scope))?;
                for (name, v) in names.iter().zip(vals.into_iter()) {
                    if name != "_" {
                        scope.define(name, v.clone_go_value());
                    }
                }
                Ok(Flow::None)
            }
            StmtKind::Assign { targets, values } => {
                let vals = self.eval_rhs_values(values, targets.len(), Some(scope))?;
                for (t, v) in targets.iter().zip(vals.into_iter()) {
                    self.assign_expr(t, v.clone_go_value(), scope, line)?;
                }
                Ok(Flow::None)
            }
            StmtKind::AugAssign { target, op, value } => {
                let cur = self.eval_expr_single(target, Some(scope))?;
                let rhs = self.eval_expr_single(value, Some(scope))?;
                let next = self.eval_binop(*op, cur, rhs, line)?;
                self.assign_expr(target, next, scope, line)?;
                Ok(Flow::None)
            }
            StmtKind::IncDec { target, inc } => {
                let cur = self.eval_expr_single(target, Some(scope))?;
                let delta = if *inc { 1 } else { -1 };
                let next = match cur {
                    Value::Int(v) => Value::Int(v.wrapping_add(delta)),
                    Value::Float(v) => Value::Float(v + delta as f64),
                    _ => return Err(format!("line {line}: invalid operand for ++/--")),
                };
                self.assign_expr(target, next, scope, line)?;
                Ok(Flow::None)
            }
            StmtKind::Expr(e) => {
                let _ = self.eval_expr(e, Some(scope))?;
                Ok(Flow::None)
            }
            StmtKind::If {
                init,
                cond,
                then_body,
                else_body,
            } => {
                scope.push();
                let res = (|| {
                    if let Some(init_stmt) = init {
                        let _ = self.exec_stmt(init_stmt, scope)?;
                    }
                    if self.eval_expr_single(cond, Some(scope))?.as_bool(line)? {
                        self.exec_block(then_body, scope)
                    } else if !else_body.is_empty() {
                        self.exec_block(else_body, scope)
                    } else {
                        Ok(Flow::None)
                    }
                })();
                scope.pop();
                res
            }
            StmtKind::For {
                init,
                cond,
                post,
                body,
            } => {
                scope.push();
                let res = (|| {
                    if let Some(init_stmt) = init {
                        let _ = self.exec_stmt(init_stmt, scope)?;
                    }
                    let mut guard = 0usize;
                    loop {
                        if let Some(c) = cond {
                            if !self.eval_expr_single(c, Some(scope))?.as_bool(line)? {
                                break;
                            }
                        }
                        guard += 1;
                        if guard > 1_000_000 {
                            return Err(format!("line {line}: loop iteration limit exceeded"));
                        }
                        match self.exec_block(body, scope)? {
                            Flow::None | Flow::Continue => {}
                            Flow::Break => break,
                            Flow::Return(v) => return Ok(Flow::Return(v)),
                        }
                        if let Some(p) = post {
                            let _ = self.exec_stmt(p, scope)?;
                        }
                    }
                    Ok(Flow::None)
                })();
                scope.pop();
                res
            }
            StmtKind::ForRange {
                key,
                val,
                assign_existing,
                iter,
                body,
            } => {
                let seq = self.eval_expr_single(iter, Some(scope))?;
                let pairs: Vec<(Value, Value)> = match seq {
                    Value::Slice(s) => s
                        .borrow()
                        .items
                        .iter()
                        .enumerate()
                        .map(|(i, v)| (Value::Int(i as i64), v.clone()))
                        .collect(),
                    Value::Map(m) => m
                        .borrow()
                        .entries
                        .iter()
                        .map(|(k, v)| {
                            let kv = match k {
                                MapKey::Int(n) => Value::Int(*n),
                                MapKey::Str(s) => Value::Str(s.clone()),
                                MapKey::Bool(b) => Value::Bool(*b),
                            };
                            (kv, v.clone())
                        })
                        .collect(),
                    Value::Str(s) => s
                        .char_indices()
                        .map(|(i, c)| (Value::Int(i as i64), Value::Int(c as i64)))
                        .collect(),
                    Value::Int(n) => (0..n.max(0))
                        .map(|i| (Value::Int(i), Value::Int(i)))
                        .collect(),
                    _ => return Err(format!("line {line}: cannot range over value")),
                };
                for (k, v) in pairs {
                    scope.push();
                    if let Some(kn) = key {
                        if kn != "_" {
                            if *assign_existing {
                                self.set_var(kn, k, Some(scope), line)?;
                            } else {
                                scope.define(kn, k);
                            }
                        }
                    }
                    if let Some(vn) = val {
                        if vn != "_" {
                            if *assign_existing {
                                self.set_var(vn, v.clone_go_value(), Some(scope), line)?;
                            } else {
                                scope.define(vn, v.clone_go_value());
                            }
                        }
                    }
                    let flow = self.exec_stmts_in_current_frame(body, scope)?;
                    scope.pop();
                    match flow {
                        Flow::None | Flow::Continue => {}
                        Flow::Break => break,
                        Flow::Return(rv) => return Ok(Flow::Return(rv)),
                    }
                }
                Ok(Flow::None)
            }
            StmtKind::Switch {
                init,
                tag,
                cases,
                default_body,
            } => {
                scope.push();
                let res = (|| {
                    if let Some(init_stmt) = init {
                        let _ = self.exec_stmt(init_stmt, scope)?;
                    }
                    let tag_val = match tag {
                        Some(t) => Some(self.eval_expr_single(t, Some(scope))?),
                        None => None,
                    };
                    let mut matched_body: Option<&Vec<Stmt>> = None;
                    for (exprs, body) in cases {
                        let mut hit = false;
                        for ce in exprs {
                            let cv = self.eval_expr_single(ce, Some(scope))?;
                            hit = match &tag_val {
                                Some(tv) => tv.eq_val(&cv),
                                None => cv.as_bool(ce.line)?,
                            };
                            if hit {
                                break;
                            }
                        }
                        if hit {
                            matched_body = Some(body);
                            break;
                        }
                    }
                    let chosen = matched_body.or(default_body.as_ref());
                    if let Some(body) = chosen {
                        match self.exec_block(body, scope)? {
                            Flow::Break | Flow::None => Ok(Flow::None),
                            Flow::Continue => Ok(Flow::Continue),
                            Flow::Return(rv) => Ok(Flow::Return(rv)),
                        }
                    } else {
                        Ok(Flow::None)
                    }
                })();
                scope.pop();
                res
            }
            StmtKind::Return(exprs) => {
                let mut vals = Vec::with_capacity(exprs.len());
                for e in exprs {
                    vals.push(self.eval_expr_single(e, Some(scope))?);
                }
                Ok(Flow::Return(vals))
            }
            StmtKind::Break => Ok(Flow::Break),
            StmtKind::Continue => Ok(Flow::Continue),
        }
    }

    fn eval_rhs_values(
        &mut self,
        exprs: &[Expr],
        expected: usize,
        scope: Option<&Scope>,
    ) -> Result<Vec<Value>, String> {
        if exprs.len() == 1 && expected > 1 {
            let v = self.eval_expr(&exprs[0], scope)?;
            if let Value::Multi(items) = v {
                if items.len() == expected {
                    return Ok(items);
                }
            }
            return Err(format!("line {}: assignment count mismatch", exprs[0].line));
        }
        if exprs.len() != expected {
            return Err(format!(
                "line {}: expected {expected} values, got {}",
                exprs.first().map(|e| e.line).unwrap_or(1),
                exprs.len()
            ));
        }
        let mut out = Vec::with_capacity(expected);
        for e in exprs {
            out.push(self.eval_expr_single(e, scope)?);
        }
        Ok(out)
    }

    fn assign_expr(&mut self, target: &Expr, val: Value, scope: &mut Scope, line: usize) -> Result<(), String> {
        match &target.kind {
            ExprKind::Ident(name) => {
                if name == "_" {
                    return Ok(());
                }
                self.set_var(name, val, Some(scope), line)
            }
            ExprKind::Field { obj, name } => {
                let o = self.eval_expr_single(obj, Some(scope))?;
                match o {
                    Value::Struct(_, fields) => {
                        fields.borrow_mut().insert(name.clone(), val);
                        Ok(())
                    }
                    _ => Err(format!("line {line}: cannot assign field '.{name}'")),
                }
            }
            ExprKind::Index { obj, idx } => {
                let o = self.eval_expr_single(obj, Some(scope))?;
                let i = self.eval_expr_single(idx, Some(scope))?;
                match o {
                    Value::Slice(s) => {
                        let k = i.as_i64(line)?;
                        let mut b = s.borrow_mut();
                        if k < 0 || (k as usize) >= b.items.len() {
                            return Err(format!("line {line}: slice index {k} out of range"));
                        }
                        b.items[k as usize] = val;
                        Ok(())
                    }
                    Value::Map(m) => {
                        let key = i.as_map_key(line)?;
                        m.borrow_mut().entries.insert(key, val);
                        Ok(())
                    }
                    _ => Err(format!("line {line}: target is not indexable")),
                }
            }
            _ => Err(format!("line {line}: invalid assignment target")),
        }
    }

    fn eval_expr_single(&mut self, expr: &Expr, scope: Option<&Scope>) -> Result<Value, String> {
        match self.eval_expr(expr, scope)? {
            Value::Multi(mut xs) => Ok(xs.drain(..).next().unwrap_or(Value::Nil)),
            v => Ok(v),
        }
    }

    fn eval_expr(&mut self, expr: &Expr, scope: Option<&Scope>) -> Result<Value, String> {
        let line = expr.line;
        match &expr.kind {
            ExprKind::Nil => Ok(Value::Nil),
            ExprKind::Bool(b) => Ok(Value::Bool(*b)),
            ExprKind::Int(v) => Ok(Value::Int(*v)),
            ExprKind::Float(v) => Ok(Value::Float(*v)),
            ExprKind::Str(s) => Ok(Value::Str(s.clone())),
            ExprKind::Iota => Ok(Value::Int(self.iota_val)),
            ExprKind::Ident(name) => self.get_var(name, scope, line),
            ExprKind::TypeArg(_) => Err(format!("line {line}: unexpected type expression")),
            ExprKind::CompositeLit { ty, elems } => self.eval_composite(ty.as_ref(), elems, scope, line),
            ExprKind::Field { obj, name } => {
                let o = self.eval_expr_single(obj, scope)?;
                match o {
                    Value::Pkg("tf") => match name.as_str() {
                        "Buy" => Ok(Value::Int(0)),
                        "Sell" => Ok(Value::Int(1)),
                        "SignalNone" => Ok(Value::Int(0)),
                        "SignalBuy" => Ok(Value::Int(1)),
                        "SignalTakeProfit" => Ok(Value::Int(2)),
                        "SignalStopLoss" => Ok(Value::Int(3)),
                        "SignalArbLeg" => Ok(Value::Int(4)),
                        _ => Ok(Value::PkgFn("tf", leak_tf_fn(name, line)?)),
                    },
                    Value::Pkg("math") => match name.as_str() {
                        "Pi" => Ok(Value::Float(std::f64::consts::PI)),
                        "E" => Ok(Value::Float(std::f64::consts::E)),
                        "MaxFloat64" => Ok(Value::Float(f64::MAX)),
                        "Min" | "Max" | "Abs" | "Floor" | "Ceil" | "Sqrt" | "Round" | "Pow" | "Log" | "Exp"
                        | "IsNaN" | "IsInf" | "NaN" => Ok(Value::PkgFn("math", leak_math_fn(name, line)?)),
                        _ => Err(format!("line {line}: undefined math.{name}")),
                    },
                    Value::Pkg("fmt") => match name.as_str() {
                        "Sprintf" => Ok(Value::PkgFn("fmt", "Sprintf")),
                        "Print" | "Println" | "Printf" => Ok(Value::PkgFn("fmt", "Noop")),
                        _ => Err(format!("line {line}: undefined fmt.{name}")),
                    },
                    Value::Pkg("strings") => match name.as_str() {
                        "ToUpper" => Ok(Value::PkgFn("strings", "ToUpper")),
                        "ToLower" => Ok(Value::PkgFn("strings", "ToLower")),
                        "TrimSpace" => Ok(Value::PkgFn("strings", "TrimSpace")),
                        "Contains" => Ok(Value::PkgFn("strings", "Contains")),
                        "HasPrefix" => Ok(Value::PkgFn("strings", "HasPrefix")),
                        "HasSuffix" => Ok(Value::PkgFn("strings", "HasSuffix")),
                        "Split" => Ok(Value::PkgFn("strings", "Split")),
                        "Join" => Ok(Value::PkgFn("strings", "Join")),
                        "ReplaceAll" => Ok(Value::PkgFn("strings", "ReplaceAll")),
                        _ => Err(format!("line {line}: undefined strings.{name}")),
                    },
                    Value::Struct(sname, fields) => {
                        if let Some(v) = fields.borrow().get(name) {
                            return Ok(v.clone());
                        }
                        if let Some(m) = self.methods.get(&(sname.clone(), name.clone())) {
                            return Ok(Value::Method(m.clone(), fields, sname));
                        }
                        Err(format!("line {line}: {sname} has no field or method '{name}'"))
                    }
                    _ => Err(format!("line {line}: cannot select field '.{name}'")),
                }
            }
            ExprKind::Index { obj, idx } => {
                let o = self.eval_expr_single(obj, scope)?;
                let i = self.eval_expr_single(idx, scope)?;
                match o {
                    Value::Slice(s) => {
                        let k = i.as_i64(line)?;
                        let b = s.borrow();
                        b.items
                            .get(k as usize)
                            .cloned()
                            .ok_or_else(|| format!("line {line}: slice index {k} out of range"))
                    }
                    Value::Map(m) => {
                        let key = i.as_map_key(line)?;
                        let b = m.borrow();
                        match b.entries.get(&key) {
                            Some(v) => Ok(Value::Multi(vec![v.clone(), Value::Bool(true)])),
                            None => Ok(Value::Multi(vec![self.zero_value(&b.val_ty), Value::Bool(false)])),
                        }
                    }
                    Value::Str(s) => {
                        let k = i.as_i64(line)?;
                        s.as_bytes()
                            .get(k as usize)
                            .map(|&b| Value::Int(b as i64))
                            .ok_or_else(|| format!("line {line}: string index {k} out of range"))
                    }
                    _ => Err(format!("line {line}: value is not indexable")),
                }
            }
            ExprKind::Slice { obj, lo, hi } => {
                let o = self.eval_expr_single(obj, scope)?;
                let lo_idx = match lo {
                    Some(e) => self.eval_expr_single(e, scope)?.as_i64(line)?.max(0) as usize,
                    None => 0,
                };
                match o {
                    Value::Slice(s) => {
                        let b = s.borrow();
                        let hi_idx = match hi {
                            Some(e) => self.eval_expr_single(e, scope)?.as_i64(line)?.max(0) as usize,
                            None => b.items.len(),
                        };
                        if lo_idx > hi_idx || hi_idx > b.items.len() {
                            return Err(format!("line {line}: slice bounds [{lo_idx}:{hi_idx}] out of range"));
                        }
                        Ok(Value::Slice(Rc::new(RefCell::new(SliceData {
                            items: b.items[lo_idx..hi_idx].to_vec(),
                            elem_ty: b.elem_ty.clone(),
                        }))))
                    }
                    Value::Str(s) => {
                        let hi_idx = match hi {
                            Some(e) => self.eval_expr_single(e, scope)?.as_i64(line)?.max(0) as usize,
                            None => s.len(),
                        };
                        let bytes = s.as_bytes();
                        if lo_idx > hi_idx || hi_idx > bytes.len() {
                            return Err(format!("line {line}: string slice bounds out of range"));
                        }
                        let sub = String::from_utf8(bytes[lo_idx..hi_idx].to_vec())
                            .map_err(|_| format!("line {line}: invalid UTF-8 slice"))?;
                        Ok(Value::Str(sub))
                    }
                    _ => Err(format!("line {line}: cannot slice value")),
                }
            }
            ExprKind::Unary { op, rhs } => {
                let v = self.eval_expr_single(rhs, scope)?;
                match op {
                    UnOp::Not => Ok(Value::Bool(!v.as_bool(line)?)),
                    UnOp::Neg => match v {
                        Value::Int(x) => Ok(Value::Int(x.wrapping_neg())),
                        Value::Float(x) => Ok(Value::Float(-x)),
                        _ => Err(format!("line {line}: invalid operand for unary '-'")),
                    },
                    UnOp::Pos => match v {
                        Value::Int(x) => Ok(Value::Int(x)),
                        Value::Float(x) => Ok(Value::Float(x)),
                        _ => Err(format!("line {line}: invalid operand for unary '+'")),
                    },
                    UnOp::BitNot => Ok(Value::Int(!v.as_i64(line)?)),
                    UnOp::Addr | UnOp::Deref => Ok(v),
                }
            }
            ExprKind::Binary {
                op: BinOp::And,
                lhs,
                rhs,
            } => {
                let l = self.eval_expr_single(lhs, scope)?.as_bool(line)?;
                if !l {
                    Ok(Value::Bool(false))
                } else {
                    Ok(Value::Bool(self.eval_expr_single(rhs, scope)?.as_bool(line)?))
                }
            }
            ExprKind::Binary {
                op: BinOp::Or,
                lhs,
                rhs,
            } => {
                let l = self.eval_expr_single(lhs, scope)?.as_bool(line)?;
                if l {
                    Ok(Value::Bool(true))
                } else {
                    Ok(Value::Bool(self.eval_expr_single(rhs, scope)?.as_bool(line)?))
                }
            }
            ExprKind::Binary { op, lhs, rhs } => {
                let l = self.eval_expr_single(lhs, scope)?;
                let r = self.eval_expr_single(rhs, scope)?;
                self.eval_binop(*op, l, r, line)
            }
            ExprKind::Call { callee, args } => {
                if let ExprKind::Ident(name) = &callee.kind {
                    if name == "make" {
                        return self.eval_make(args, scope, line);
                    }
                }
                let c = self.eval_expr_single(callee, scope)?;
                let mut eval_args = Vec::with_capacity(args.len());
                for a in args {
                    eval_args.push(self.eval_expr_single(a, scope)?);
                }
                match c {
                    Value::Func(f) => self.call_func(&f, None, eval_args, line),
                    Value::Method(f, recv_fields, recv_name) => {
                        self.call_func(&f, Some((recv_name, recv_fields)), eval_args, line)
                    }
                    Value::Builtin(name) => self.call_builtin(name, eval_args, line),
                    Value::PkgFn("tf", name) => call_tf_fn(name, eval_args, line),
                    Value::PkgFn("math", name) => call_math_fn(name, eval_args, line),
                    Value::PkgFn("fmt", name) => call_fmt_fn(name, eval_args, line),
                    Value::PkgFn("strings", name) => call_strings_fn(name, eval_args, line),
                    _ => Err(format!("line {line}: value is not callable")),
                }
            }
        }
    }

    fn eval_composite(
        &mut self,
        ty: Option<&TypeExpr>,
        elems: &[crate::parser::CompElem],
        scope: Option<&Scope>,
        line: usize,
    ) -> Result<Value, String> {
        match ty {
            Some(TypeExpr::Slice(elem_ty)) | Some(TypeExpr::Array(elem_ty, _)) => {
                let mut items = Vec::with_capacity(elems.len());
                for el in elems {
                    let v = match &el.val.kind {
                        ExprKind::CompositeLit { ty: None, elems: sub } => {
                            self.eval_composite(Some(elem_ty), sub, scope, el.val.line)?
                        }
                        _ => self.eval_expr_single(&el.val, scope)?,
                    };
                    items.push(self.coerce_to_type(v, elem_ty, line)?);
                }
                Ok(Value::Slice(Rc::new(RefCell::new(SliceData {
                    items,
                    elem_ty: Some((**elem_ty).clone()),
                }))))
            }
            Some(TypeExpr::Map(_, val_ty)) => {
                let mut entries = BTreeMap::new();
                for el in elems {
                    let k_expr = el
                        .key
                        .as_ref()
                        .ok_or_else(|| format!("line {line}: map literal element missing key"))?;
                    let key = self.eval_expr_single(k_expr, scope)?.as_map_key(line)?;
                    let v = match &el.val.kind {
                        ExprKind::CompositeLit { ty: None, elems: sub } => {
                            self.eval_composite(Some(val_ty), sub, scope, el.val.line)?
                        }
                        _ => self.eval_expr_single(&el.val, scope)?,
                    };
                    entries.insert(key, self.coerce_to_type(v, val_ty, line)?);
                }
                Ok(Value::Map(Rc::new(RefCell::new(MapData {
                    entries,
                    val_ty: (**val_ty).clone(),
                }))))
            }
            Some(TypeExpr::Named(name)) => {
                let field_decls = self
                    .structs
                    .get(name)
                    .cloned()
                    .ok_or_else(|| format!("line {line}: unknown struct type '{name}'"))?;
                let mut map = BTreeMap::new();
                for f in &field_decls {
                    map.insert(f.name.clone(), self.zero_value(&f.ty));
                }
                let keyed = elems.iter().any(|e| e.key.is_some());
                if keyed {
                    for el in elems {
                        let k = match &el.key {
                            Some(Expr {
                                kind: ExprKind::Ident(fnm),
                                ..
                            }) => fnm.clone(),
                            _ => return Err(format!("line {line}: expected field name in struct literal")),
                        };
                        let v = self.eval_expr_single(&el.val, scope)?;
                        if let Some(fd) = field_decls.iter().find(|f| f.name == k) {
                            map.insert(k, self.coerce_to_type(v, &fd.ty, line)?);
                        } else {
                            return Err(format!("line {line}: unknown field '{k}' on struct '{name}'"));
                        }
                    }
                } else {
                    for (idx, el) in elems.iter().enumerate() {
                        let fd = field_decls
                            .get(idx)
                            .ok_or_else(|| format!("line {line}: too many fields in '{name}' literal"))?;
                        let v = self.eval_expr_single(&el.val, scope)?;
                        map.insert(fd.name.clone(), self.coerce_to_type(v, &fd.ty, line)?);
                    }
                }
                Ok(Value::Struct(name.clone(), Rc::new(RefCell::new(map))))
            }
            _ => Err(format!("line {line}: missing type in composite literal")),
        }
    }

    fn eval_make(&mut self, args: &[Expr], scope: Option<&Scope>, line: usize) -> Result<Value, String> {
        let Some(Expr {
            kind: ExprKind::TypeArg(ty),
            ..
        }) = args.first()
        else {
            return Err(format!("line {line}: make() requires a type as first argument"));
        };
        match ty {
            TypeExpr::Slice(elem_ty) => {
                let len = if args.len() >= 2 {
                    self.eval_expr_single(&args[1], scope)?.as_i64(line)?.max(0) as usize
                } else {
                    return Err(format!("line {line}: make([]T, len) requires length"));
                };
                let mut items = Vec::with_capacity(len);
                for _ in 0..len {
                    items.push(self.zero_value(elem_ty));
                }
                Ok(Value::Slice(Rc::new(RefCell::new(SliceData {
                    items,
                    elem_ty: Some((**elem_ty).clone()),
                }))))
            }
            TypeExpr::Map(_, val_ty) => Ok(Value::Map(Rc::new(RefCell::new(MapData {
                entries: BTreeMap::new(),
                val_ty: (**val_ty).clone(),
            })))),
            _ => Err(format!("line {line}: unsupported type for make()")),
        }
    }

    fn call_func(
        &mut self,
        func: &FuncDecl,
        recv: Option<(String, Rc<RefCell<BTreeMap<String, Value>>>)>,
        args: Vec<Value>,
        line: usize,
    ) -> Result<Value, String> {
        let mut sc = Scope::new();
        if let Some((rname, rfields)) = recv {
            if let Some(rn) = &func.receiver_name {
                sc.define(rn, Value::Struct(rname, rfields));
            }
        }
        for (idx, param) in func.params.iter().enumerate() {
            if param.variadic {
                let rest = if idx < args.len() {
                    args[idx..].to_vec()
                } else {
                    Vec::new()
                };
                sc.define(
                    &param.name,
                    Value::Slice(Rc::new(RefCell::new(SliceData {
                        items: rest,
                        elem_ty: Some(param.ty.clone()),
                    }))),
                );
                break;
            }
            let raw = args
                .get(idx)
                .ok_or_else(|| format!("line {line}: {}() missing argument '{}'", func.name, param.name))?;
            let coerced = self.coerce_to_type(raw.clone_go_value(), &param.ty, line)?;
            sc.define(&param.name, coerced);
        }
        for (rname, rty) in &func.named_returns {
            if !rname.starts_with("_ret") {
                sc.define(rname, self.zero_value(rty));
            }
        }

        match self.exec_stmts_in_current_frame(&func.body, &mut sc)? {
            Flow::None => {
                if func.named_returns.is_empty() {
                    Ok(Value::Nil)
                } else if func.named_returns.len() == 1 {
                    let (rn, rty) = &func.named_returns[0];
                    if rn.starts_with("_ret") {
                        Ok(self.zero_value(rty))
                    } else {
                        Ok(sc.get(rn).unwrap_or(Value::Nil))
                    }
                } else {
                    let vals = func
                        .named_returns
                        .iter()
                        .map(|(rn, rty)| sc.get(rn).unwrap_or_else(|| self.zero_value(rty)))
                        .collect();
                    Ok(Value::Multi(vals))
                }
            }
            Flow::Return(mut vals) => {
                if vals.is_empty() && !func.named_returns.is_empty() {
                    vals = func
                        .named_returns
                        .iter()
                        .map(|(rn, rty)| sc.get(rn).unwrap_or_else(|| self.zero_value(rty)))
                        .collect();
                }
                if vals.is_empty() {
                    Ok(Value::Nil)
                } else if vals.len() == 1 {
                    Ok(vals.into_iter().next().unwrap())
                } else {
                    Ok(Value::Multi(vals))
                }
            }
            Flow::Break => Err(format!("line {line}: break outside loop")),
            Flow::Continue => Err(format!("line {line}: continue outside loop")),
        }
    }

    fn eval_binop(&self, op: BinOp, l: Value, r: Value, line: usize) -> Result<Value, String> {
        match op {
            BinOp::Eq => Ok(Value::Bool(l.eq_val(&r))),
            BinOp::Ne => Ok(Value::Bool(!l.eq_val(&r))),
            BinOp::Add => match (l, r) {
                (Value::Int(a), Value::Int(b)) => Ok(Value::Int(a.wrapping_add(b))),
                (Value::Str(a), Value::Str(b)) => Ok(Value::Str(a + &b)),
                (a, b) => Ok(Value::Float(a.as_f64(line)? + b.as_f64(line)?)),
            },
            BinOp::Sub => match (l, r) {
                (Value::Int(a), Value::Int(b)) => Ok(Value::Int(a.wrapping_sub(b))),
                (a, b) => Ok(Value::Float(a.as_f64(line)? - b.as_f64(line)?)),
            },
            BinOp::Mul => match (l, r) {
                (Value::Int(a), Value::Int(b)) => Ok(Value::Int(a.wrapping_mul(b))),
                (a, b) => Ok(Value::Float(a.as_f64(line)? * b.as_f64(line)?)),
            },
            BinOp::Div => match (l, r) {
                (Value::Int(a), Value::Int(b)) => {
                    if b == 0 {
                        return Err(format!("line {line}: integer divide by zero"));
                    }
                    Ok(Value::Int(a / b))
                }
                (a, b) => {
                    let d = b.as_f64(line)?;
                    if d == 0.0 {
                        return Err(format!("line {line}: divide by zero"));
                    }
                    Ok(Value::Float(a.as_f64(line)? / d))
                }
            },
            BinOp::Mod => {
                let a = l.as_i64(line)?;
                let b = r.as_i64(line)?;
                if b == 0 {
                    return Err(format!("line {line}: modulo by zero"));
                }
                Ok(Value::Int(a % b))
            }
            BinOp::BitAnd => Ok(Value::Int(l.as_i64(line)? & r.as_i64(line)?)),
            BinOp::BitOr => Ok(Value::Int(l.as_i64(line)? | r.as_i64(line)?)),
            BinOp::BitXor => Ok(Value::Int(l.as_i64(line)? ^ r.as_i64(line)?)),
            BinOp::BitClear => Ok(Value::Int(l.as_i64(line)? & !r.as_i64(line)?)),
            BinOp::Shl => Ok(Value::Int(l.as_i64(line)?.wrapping_shl(r.as_i64(line)? as u32))),
            BinOp::Shr => Ok(Value::Int(l.as_i64(line)?.wrapping_shr(r.as_i64(line)? as u32))),
            BinOp::Lt | BinOp::Le | BinOp::Gt | BinOp::Ge => {
                let ord = match (&l, &r) {
                    (Value::Int(a), Value::Int(b)) => a.cmp(b),
                    (Value::Str(a), Value::Str(b)) => a.cmp(b),
                    _ => {
                        let a = l.as_f64(line)?;
                        let b = r.as_f64(line)?;
                        a.partial_cmp(&b)
                            .ok_or_else(|| format!("line {line}: NaN comparison"))?
                    }
                };
                let ok = match op {
                    BinOp::Lt => ord == std::cmp::Ordering::Less,
                    BinOp::Le => ord != std::cmp::Ordering::Greater,
                    BinOp::Gt => ord == std::cmp::Ordering::Greater,
                    BinOp::Ge => ord != std::cmp::Ordering::Less,
                    _ => unreachable!(),
                };
                Ok(Value::Bool(ok))
            }
            BinOp::And | BinOp::Or => unreachable!(),
        }
    }

    fn call_builtin(&self, name: &str, args: Vec<Value>, line: usize) -> Result<Value, String> {
        match name {
            "len" => {
                if args.len() != 1 {
                    return Err(format!("line {line}: len() expects 1 argument"));
                }
                let n = match &args[0] {
                    Value::Slice(s) => s.borrow().items.len(),
                    Value::Map(m) => m.borrow().entries.len(),
                    Value::Str(s) => s.len(),
                    Value::Nil => 0,
                    _ => return Err(format!("line {line}: invalid argument to len()")),
                };
                Ok(Value::Int(n as i64))
            }
            "append" => {
                if args.is_empty() {
                    return Err(format!("line {line}: append() expects at least 1 argument"));
                }
                match &args[0] {
                    Value::Slice(s) => {
                        let mut out = s.borrow().items.clone();
                        let elem_ty = s.borrow().elem_ty.clone();
                        for v in args.into_iter().skip(1) {
                            let val = if let Some(t) = &elem_ty {
                                self.coerce_to_type(v, t, line)?
                            } else {
                                v
                            };
                            out.push(val);
                        }
                        Ok(Value::Slice(Rc::new(RefCell::new(SliceData {
                            items: out,
                            elem_ty,
                        }))))
                    }
                    Value::Nil => {
                        let out: Vec<Value> = args.into_iter().skip(1).collect();
                        Ok(Value::Slice(Rc::new(RefCell::new(SliceData {
                            items: out,
                            elem_ty: None,
                        }))))
                    }
                    _ => Err(format!("line {line}: first argument to append() must be a slice")),
                }
            }
            "delete" => {
                if args.len() != 2 {
                    return Err(format!("line {line}: delete() expects 2 arguments"));
                }
                if let Value::Map(m) = &args[0] {
                    let k = args[1].as_map_key(line)?;
                    m.borrow_mut().entries.remove(&k);
                }
                Ok(Value::Nil)
            }
            "clear" => {
                if args.len() != 1 {
                    return Err(format!("line {line}: clear() expects 1 argument"));
                }
                match &args[0] {
                    Value::Map(m) => m.borrow_mut().entries.clear(),
                    Value::Slice(s) => {
                        let mut b = s.borrow_mut();
                        let zero = b
                            .elem_ty
                            .as_ref()
                            .map(|t| self.zero_value(t))
                            .unwrap_or(Value::Nil);
                        for item in b.items.iter_mut() {
                            *item = zero.clone();
                        }
                    }
                    _ => return Err(format!("line {line}: clear() expects map or slice")),
                }
                Ok(Value::Nil)
            }
            "min" | "max" => {
                if args.is_empty() {
                    return Err(format!("line {line}: {name}() expects at least 1 argument"));
                }
                let is_max = name == "max";
                let all_int = args.iter().all(|v| matches!(v, Value::Int(_)));
                if all_int {
                    let mut best = args[0].as_i64(line)?;
                    for a in &args[1..] {
                        let x = a.as_i64(line)?;
                        if (is_max && x > best) || (!is_max && x < best) {
                            best = x;
                        }
                    }
                    Ok(Value::Int(best))
                } else {
                    let mut best = args[0].as_f64(line)?;
                    for a in &args[1..] {
                        let x = a.as_f64(line)?;
                        if (is_max && x > best) || (!is_max && x < best) {
                            best = x;
                        }
                    }
                    Ok(Value::Float(best))
                }
            }
            "int" | "int8" | "int16" | "int32" | "int64" | "uint" | "uint8" | "uint16" | "uint32" | "uint64"
            | "byte" | "rune" => {
                if args.len() != 1 {
                    return Err(format!("line {line}: {name}() expects 1 argument"));
                }
                Ok(Value::Int(args[0].as_i64(line)?))
            }
            "float32" | "float64" => {
                if args.len() != 1 {
                    return Err(format!("line {line}: {name}() expects 1 argument"));
                }
                Ok(Value::Float(args[0].as_f64(line)?))
            }
            "string" => {
                if args.len() != 1 {
                    return Err(format!("line {line}: string() expects 1 argument"));
                }
                match &args[0] {
                    Value::Str(s) => Ok(Value::Str(s.clone())),
                    Value::Int(cp) => Ok(Value::Str(
                        char::from_u32(*cp as u32).unwrap_or('\u{FFFD}').to_string(),
                    )),
                    Value::Slice(s) => {
                        let bytes: Vec<u8> = s
                            .borrow()
                            .items
                            .iter()
                            .filter_map(|x| match x {
                                Value::Int(b) => Some(*b as u8),
                                _ => None,
                            })
                            .collect();
                        Ok(Value::Str(String::from_utf8_lossy(&bytes).into_owned()))
                    }
                    _ => Err(format!("line {line}: cannot convert to string")),
                }
            }
            "bool" => {
                if args.len() != 1 {
                    return Err(format!("line {line}: bool() expects 1 argument"));
                }
                Ok(Value::Bool(args[0].as_bool(line)?))
            }
            _ => Err(format!("line {line}: unknown builtin '{name}'")),
        }
    }
}

fn leak_tf_fn(name: &str, line: usize) -> Result<&'static str, String> {
    match name {
        "InstrumentCount" => Ok("InstrumentCount"),
        "TargetInstrument" => Ok("TargetInstrument"),
        "FindInstrument" => Ok("FindInstrument"),
        "InstrumentPriceScale" => Ok("InstrumentPriceScale"),
        "InstrumentQtyScale" => Ok("InstrumentQtyScale"),
        "InstrumentQuoteScale" => Ok("InstrumentQuoteScale"),
        "InstrumentPriceTickAtoms" => Ok("InstrumentPriceTickAtoms"),
        "InstrumentQtyStepAtoms" => Ok("InstrumentQtyStepAtoms"),
        "FeePpm" => Ok("FeePpm"),
        "MakerFeePpm" => Ok("MakerFeePpm"),
        "Param" => Ok("Param"),
        "ParamStr" => Ok("ParamStr"),
        "ParamInt" => Ok("ParamInt"),
        "ParamI64" => Ok("ParamI64"),
        "ParamFloat" => Ok("ParamFloat"),
        "ParamF64" => Ok("ParamF64"),
        "ParamDurationNs" => Ok("ParamDurationNs"),
        "ParamPpm" => Ok("ParamPpm"),
        "NowNs" => Ok("NowNs"),
        "Ordinal" => Ok("Ordinal"),
        "BookAvailable" => Ok("BookAvailable"),
        "BestBid" => Ok("BestBid"),
        "BestAsk" => Ok("BestAsk"),
        "BestBidQty" => Ok("BestBidQty"),
        "BestAskQty" => Ok("BestAskQty"),
        "BestBidAtoms" => Ok("BestBidAtoms"),
        "BestAskAtoms" => Ok("BestAskAtoms"),
        "BestBidQtyAtoms" => Ok("BestBidQtyAtoms"),
        "BestAskQtyAtoms" => Ok("BestAskQtyAtoms"),
        "BuysAllowed" => Ok("BuysAllowed"),
        "SellsAllowed" => Ok("SellsAllowed"),
        "Available" => Ok("Available"),
        "AvailableAtoms" => Ok("AvailableAtoms"),
        "CostBasis" => Ok("CostBasis"),
        "OpenOrderCount" => Ok("OpenOrderCount"),
        "OpenOrderID" => Ok("OpenOrderID"),
        "OpenOrderSide" => Ok("OpenOrderSide"),
        "OpenOrderInstrument" => Ok("OpenOrderInstrument"),
        "OpenOrderPrice" => Ok("OpenOrderPrice"),
        "OpenOrderQty" => Ok("OpenOrderQty"),
        "BuyMarket" => Ok("BuyMarket"),
        "SellMarket" => Ok("SellMarket"),
        "BuyLimit" => Ok("BuyLimit"),
        "SellLimit" => Ok("SellLimit"),
        "PlaceMarket" => Ok("PlaceMarket"),
        "PlaceMarketAtoms" => Ok("PlaceMarketAtoms"),
        "PlaceLimit" => Ok("PlaceLimit"),
        "PlaceLimitAtoms" => Ok("PlaceLimitAtoms"),
        "Cancel" => Ok("Cancel"),
        "Notice" => Ok("Notice"),
        "SetStatus" => Ok("SetStatus"),
        "Fail" => Ok("Fail"),
        _ => Err(format!("line {line}: tf has no symbol '{name}'")),
    }
}

fn leak_math_fn(name: &str, line: usize) -> Result<&'static str, String> {
    match name {
        "Min" => Ok("Min"),
        "Max" => Ok("Max"),
        "Abs" => Ok("Abs"),
        "Floor" => Ok("Floor"),
        "Ceil" => Ok("Ceil"),
        "Sqrt" => Ok("Sqrt"),
        "Round" => Ok("Round"),
        "Pow" => Ok("Pow"),
        "Log" => Ok("Log"),
        "Exp" => Ok("Exp"),
        "IsNaN" => Ok("IsNaN"),
        "IsInf" => Ok("IsInf"),
        "NaN" => Ok("NaN"),
        _ => Err(format!("line {line}: math has no symbol '{name}'")),
    }
}

fn param_exists(key: &str) -> bool {
    let kb = key.as_bytes();
    unsafe { abi::tf_param_raw(kb.as_ptr() as i32, kb.len() as i32, 0, 0) >= 0 }
}

fn call_tf_fn(name: &str, args: Vec<Value>, line: usize) -> Result<Value, String> {
    let inst_arg = |idx: usize| -> Result<i32, String> {
        match args.get(idx) {
            Some(v) => Ok(v.as_i64(line)? as i32),
            None => Ok(0),
        }
    };

    match name {
        "InstrumentCount" => Ok(Value::Int(unsafe { abi::tf_instrument_count() } as i64)),
        "TargetInstrument" => Ok(Value::Int(unsafe { abi::tf_target_instrument() } as i64)),
        "FindInstrument" => {
            let sym = args
                .first()
                .ok_or_else(|| format!("line {line}: tf.FindInstrument expects 1 arg"))?
                .as_str(line)?;
            let b = sym.as_bytes();
            Ok(Value::Int(unsafe { abi::tf_find_instrument(b.as_ptr() as i32, b.len() as i32) } as i64))
        }
        "InstrumentPriceScale" => Ok(Value::Int(unsafe { abi::tf_instrument_price_scale(inst_arg(0)?) })),
        "InstrumentQtyScale" => Ok(Value::Int(unsafe { abi::tf_instrument_qty_scale(inst_arg(0)?) })),
        "InstrumentQuoteScale" => Ok(Value::Int(unsafe { abi::tf_instrument_quote_scale(inst_arg(0)?) })),
        "InstrumentPriceTickAtoms" => Ok(Value::Int(unsafe { abi::tf_instrument_price_tick_atoms(inst_arg(0)?) })),
        "InstrumentQtyStepAtoms" => Ok(Value::Int(unsafe { abi::tf_instrument_qty_step_atoms(inst_arg(0)?) })),
        "FeePpm" => Ok(Value::Int(unsafe { abi::tf_fee_ppm() })),
        "MakerFeePpm" => Ok(Value::Int(unsafe { abi::tf_maker_fee_ppm() })),

        "Param" | "ParamStr" => {
            let key = args
                .first()
                .ok_or_else(|| format!("line {line}: tf.{name} expects key"))?
                .as_str(line)?;
            let kb = key.as_bytes();
            let raw_len = unsafe { abi::tf_param_raw(kb.as_ptr() as i32, kb.len() as i32, 0, 0) };
            if raw_len < 0 {
                if let Some(def) = args.get(1) {
                    return Ok(def.clone());
                }
                return Err(format!("missing required parameter '{key}'"));
            }
            if raw_len == 0 {
                return Ok(Value::Str(String::new()));
            }
            let mut buf = vec![0u8; raw_len as usize];
            unsafe {
                abi::tf_param_raw(
                    kb.as_ptr() as i32,
                    kb.len() as i32,
                    buf.as_mut_ptr() as i32,
                    raw_len,
                );
            }
            let s = String::from_utf8(buf).map_err(|_| format!("parameter '{key}' is not UTF-8"))?;
            Ok(Value::Str(s))
        }
        "ParamInt" | "ParamI64" => {
            let key = args
                .first()
                .ok_or_else(|| format!("line {line}: tf.{name} expects key"))?
                .as_str(line)?;
            if !param_exists(&key) {
                if let Some(def) = args.get(1) {
                    return Ok(Value::Int(def.as_i64(line)?));
                }
                return Err(format!("missing required parameter '{key}'"));
            }
            let kb = key.as_bytes();
            Ok(Value::Int(unsafe { abi::tf_param_i64(kb.as_ptr() as i32, kb.len() as i32, 0) }))
        }
        "ParamFloat" | "ParamF64" => {
            let key = args
                .first()
                .ok_or_else(|| format!("line {line}: tf.{name} expects key"))?
                .as_str(line)?;
            if !param_exists(&key) {
                if let Some(def) = args.get(1) {
                    return Ok(Value::Float(def.as_f64(line)?));
                }
                return Err(format!("missing required parameter '{key}'"));
            }
            let kb = key.as_bytes();
            Ok(Value::Float(unsafe { abi::tf_param_f64(kb.as_ptr() as i32, kb.len() as i32, 0.0) }))
        }
        "ParamDurationNs" => {
            let key = args
                .first()
                .ok_or_else(|| format!("line {line}: tf.ParamDurationNs expects key"))?
                .as_str(line)?;
            if !param_exists(&key) {
                if let Some(def) = args.get(1) {
                    return Ok(Value::Int(def.as_i64(line)?));
                }
                return Err(format!("missing required parameter '{key}'"));
            }
            let kb = key.as_bytes();
            Ok(Value::Int(unsafe {
                abi::tf_param_duration_ns(kb.as_ptr() as i32, kb.len() as i32, 0)
            }))
        }
        "ParamPpm" => {
            let key = args
                .first()
                .ok_or_else(|| format!("line {line}: tf.ParamPpm expects key"))?
                .as_str(line)?;
            if !param_exists(&key) {
                if let Some(def) = args.get(1) {
                    return Ok(Value::Int(def.as_i64(line)?));
                }
                return Err(format!("missing required parameter '{key}'"));
            }
            let kb = key.as_bytes();
            Ok(Value::Int(unsafe {
                abi::tf_param_ppm(kb.as_ptr() as i32, kb.len() as i32, 0)
            }))
        }

        "NowNs" => Ok(Value::Int(unsafe { abi::tf_now_ns() })),
        "Ordinal" => Ok(Value::Int(unsafe { abi::tf_ordinal() })),
        "BookAvailable" => Ok(Value::Bool(unsafe { abi::tf_book_available(inst_arg(0)?) != 0 })),
        "BestBid" => Ok(Value::Float(unsafe { abi::tf_best_bid_f64(inst_arg(0)?) })),
        "BestAsk" => Ok(Value::Float(unsafe { abi::tf_best_ask_f64(inst_arg(0)?) })),
        "BestBidQty" => Ok(Value::Float(unsafe { abi::tf_best_bid_qty_f64(inst_arg(0)?) })),
        "BestAskQty" => Ok(Value::Float(unsafe { abi::tf_best_ask_qty_f64(inst_arg(0)?) })),
        "BestBidAtoms" => Ok(Value::Int(unsafe { abi::tf_best_bid_atoms(inst_arg(0)?) })),
        "BestAskAtoms" => Ok(Value::Int(unsafe { abi::tf_best_ask_atoms(inst_arg(0)?) })),
        "BestBidQtyAtoms" => Ok(Value::Int(unsafe { abi::tf_best_bid_qty_atoms(inst_arg(0)?) })),
        "BestAskQtyAtoms" => Ok(Value::Int(unsafe { abi::tf_best_ask_qty_atoms(inst_arg(0)?) })),

        "BuysAllowed" => Ok(Value::Bool(unsafe { abi::tf_buys_allowed() != 0 })),
        "SellsAllowed" => Ok(Value::Bool(unsafe { abi::tf_sells_allowed() != 0 })),
        "Available" => {
            let asset = args
                .first()
                .ok_or_else(|| format!("line {line}: tf.Available expects asset"))?
                .as_str(line)?;
            let b = asset.as_bytes();
            Ok(Value::Float(unsafe {
                abi::tf_asset_available_f64(b.as_ptr() as i32, b.len() as i32)
            }))
        }
        "AvailableAtoms" => {
            let asset = args
                .first()
                .ok_or_else(|| format!("line {line}: tf.AvailableAtoms expects asset"))?
                .as_str(line)?;
            let b = asset.as_bytes();
            Ok(Value::Int(unsafe {
                abi::tf_asset_available_atoms(b.as_ptr() as i32, b.len() as i32)
            }))
        }
        "CostBasis" => {
            let asset = args
                .first()
                .ok_or_else(|| format!("line {line}: tf.CostBasis expects asset"))?
                .as_str(line)?;
            let b = asset.as_bytes();
            Ok(Value::Float(unsafe {
                abi::tf_asset_cost_basis_f64(b.as_ptr() as i32, b.len() as i32)
            }))
        }
        "OpenOrderCount" => Ok(Value::Int(unsafe { abi::tf_open_order_count() } as i64)),
        "OpenOrderID" => Ok(Value::Int(unsafe { abi::tf_open_order_id(inst_arg(0)?) })),
        "OpenOrderSide" => Ok(Value::Int(unsafe { abi::tf_open_order_side(inst_arg(0)?) } as i64)),
        "OpenOrderInstrument" => Ok(Value::Int(unsafe { abi::tf_open_order_instrument(inst_arg(0)?) } as i64)),
        "OpenOrderPrice" => Ok(Value::Float(unsafe { abi::tf_open_order_price_f64(inst_arg(0)?) })),
        "OpenOrderQty" => Ok(Value::Float(unsafe { abi::tf_open_order_qty_f64(inst_arg(0)?) })),

        "BuyMarket" => {
            if args.len() < 3 {
                return Err(format!("line {line}: tf.BuyMarket expects (inst, qty, maxSpend[, signal])"));
            }
            let inst = args[0].as_i64(line)? as i32;
            let qty = args[1].as_f64(line)?;
            let spend = args[2].as_f64(line)?;
            let sig = args.get(3).map(|v| v.as_i64(line)).transpose()?.unwrap_or(1) as i32;
            Ok(Value::Int(unsafe { abi::tf_place_market_f64(inst, 0, qty, spend, sig) }))
        }
        "SellMarket" => {
            if args.len() < 2 {
                return Err(format!("line {line}: tf.SellMarket expects (inst, qty[, signal])"));
            }
            let inst = args[0].as_i64(line)? as i32;
            let qty = args[1].as_f64(line)?;
            let sig = args.get(2).map(|v| v.as_i64(line)).transpose()?.unwrap_or(2) as i32;
            Ok(Value::Int(unsafe { abi::tf_place_market_f64(inst, 1, qty, 0.0, sig) }))
        }
        "BuyLimit" => {
            if args.len() < 3 {
                return Err(format!("line {line}: tf.BuyLimit expects (inst, qty, price[, postOnly, signal])"));
            }
            let inst = args[0].as_i64(line)? as i32;
            let qty = args[1].as_f64(line)?;
            let price = args[2].as_f64(line)?;
            let post_only = if let Some(v) = args.get(3) {
                if v.as_bool(line)? { 1 } else { 0 }
            } else {
                1
            };
            let sig = args.get(4).map(|v| v.as_i64(line)).transpose()?.unwrap_or(1) as i32;
            Ok(Value::Int(unsafe {
                abi::tf_place_limit_f64(inst, 0, qty, price, post_only, sig)
            }))
        }
        "SellLimit" => {
            if args.len() < 3 {
                return Err(format!("line {line}: tf.SellLimit expects (inst, qty, price[, postOnly, signal])"));
            }
            let inst = args[0].as_i64(line)? as i32;
            let qty = args[1].as_f64(line)?;
            let price = args[2].as_f64(line)?;
            let post_only = if let Some(v) = args.get(3) {
                if v.as_bool(line)? { 1 } else { 0 }
            } else {
                1
            };
            let sig = args.get(4).map(|v| v.as_i64(line)).transpose()?.unwrap_or(2) as i32;
            Ok(Value::Int(unsafe {
                abi::tf_place_limit_f64(inst, 1, qty, price, post_only, sig)
            }))
        }
        "PlaceMarket" => {
            if args.len() < 4 {
                return Err(format!("line {line}: tf.PlaceMarket expects (inst, side, qty, maxSpend[, signal])"));
            }
            let inst = args[0].as_i64(line)? as i32;
            let side = args[1].as_i64(line)? as i32;
            let qty = args[2].as_f64(line)?;
            let spend = args[3].as_f64(line)?;
            let sig = args.get(4).map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32;
            Ok(Value::Int(unsafe {
                abi::tf_place_market_f64(inst, side, qty, spend, sig)
            }))
        }
        "PlaceMarketAtoms" => {
            if args.len() < 4 {
                return Err(format!(
                    "line {line}: tf.PlaceMarketAtoms expects (inst, side, qtyAtoms, maxSpendAtoms[, signal])"
                ));
            }
            let inst = args[0].as_i64(line)? as i32;
            let side = args[1].as_i64(line)? as i32;
            let qty = args[2].as_i64(line)?;
            let spend = args[3].as_i64(line)?;
            let sig = args.get(4).map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32;
            Ok(Value::Int(unsafe {
                abi::tf_place_market_atoms(inst, side, qty, spend, sig)
            }))
        }
        "PlaceLimit" => {
            if args.len() < 4 {
                return Err(format!(
                    "line {line}: tf.PlaceLimit expects (inst, side, qty, price[, postOnly, signal])"
                ));
            }
            let inst = args[0].as_i64(line)? as i32;
            let side = args[1].as_i64(line)? as i32;
            let qty = args[2].as_f64(line)?;
            let price = args[3].as_f64(line)?;
            let post_only = if let Some(v) = args.get(4) {
                if v.as_bool(line)? { 1 } else { 0 }
            } else {
                1
            };
            let sig = args.get(5).map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32;
            Ok(Value::Int(unsafe {
                abi::tf_place_limit_f64(inst, side, qty, price, post_only, sig)
            }))
        }
        "PlaceLimitAtoms" => {
            if args.len() < 4 {
                return Err(format!(
                    "line {line}: tf.PlaceLimitAtoms expects (inst, side, qtyAtoms, priceAtoms[, postOnly, signal])"
                ));
            }
            let inst = args[0].as_i64(line)? as i32;
            let side = args[1].as_i64(line)? as i32;
            let qty = args[2].as_i64(line)?;
            let price = args[3].as_i64(line)?;
            let post_only = if let Some(v) = args.get(4) {
                if v.as_bool(line)? { 1 } else { 0 }
            } else {
                1
            };
            let sig = args.get(5).map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32;
            Ok(Value::Int(unsafe {
                abi::tf_place_limit_atoms(inst, side, qty, price, post_only, sig)
            }))
        }
        "Cancel" => {
            let id = args
                .first()
                .ok_or_else(|| format!("line {line}: tf.Cancel expects orderID"))?
                .as_i64(line)?;
            Ok(Value::Bool(unsafe { abi::tf_cancel_order(id) != 0 }))
        }
        "Notice" => {
            let msg = args
                .first()
                .ok_or_else(|| format!("line {line}: tf.Notice expects string"))?
                .as_str(line)?;
            let b = msg.as_bytes();
            Ok(Value::Int(unsafe { abi::tf_notice(b.as_ptr() as i32, b.len() as i32) } as i64))
        }
        "SetStatus" => {
            let msg = args
                .first()
                .ok_or_else(|| format!("line {line}: tf.SetStatus expects string"))?
                .as_str(line)?;
            let b = msg.as_bytes();
            Ok(Value::Int(unsafe { abi::tf_set_status(b.as_ptr() as i32, b.len() as i32) } as i64))
        }
        "Fail" => {
            let msg = match args.first() {
                Some(v) => v.as_str(line)?,
                None => "strategy failed".to_string(),
            };
            Err(msg)
        }
        _ => Err(format!("line {line}: unknown tf.{name}")),
    }
}

fn call_math_fn(name: &str, args: Vec<Value>, line: usize) -> Result<Value, String> {
    let arg1 = |idx: usize| -> Result<f64, String> {
        args.get(idx)
            .ok_or_else(|| format!("line {line}: math.{name} missing argument"))?
            .as_f64(line)
    };
    match name {
        "Min" => Ok(Value::Float(arg1(0)?.min(arg1(1)?))),
        "Max" => Ok(Value::Float(arg1(0)?.max(arg1(1)?))),
        "Abs" => Ok(Value::Float(arg1(0)?.abs())),
        "Floor" => Ok(Value::Float(arg1(0)?.floor())),
        "Ceil" => Ok(Value::Float(arg1(0)?.ceil())),
        "Sqrt" => Ok(Value::Float(arg1(0)?.sqrt())),
        "Round" => Ok(Value::Float(arg1(0)?.round())),
        "Pow" => Ok(Value::Float(arg1(0)?.powf(arg1(1)?))),
        "Log" => Ok(Value::Float(arg1(0)?.ln())),
        "Exp" => Ok(Value::Float(arg1(0)?.exp())),
        "IsNaN" => Ok(Value::Bool(arg1(0)?.is_nan())),
        "IsInf" => {
            let v = arg1(0)?;
            let sign = args.get(1).map(|x| x.as_i64(line)).transpose()?.unwrap_or(0);
            let inf = match sign {
                s if s > 0 => v == f64::INFINITY,
                s if s < 0 => v == f64::NEG_INFINITY,
                _ => v.is_infinite(),
            };
            Ok(Value::Bool(inf))
        }
        "NaN" => Ok(Value::Float(f64::NAN)),
        _ => Err(format!("line {line}: unknown math.{name}")),
    }
}

fn call_fmt_fn(name: &str, args: Vec<Value>, line: usize) -> Result<Value, String> {
    if name == "Noop" {
        return Ok(Value::Int(0));
    }
    if name != "Sprintf" {
        return Err(format!("line {line}: unknown fmt.{name}"));
    }
    if args.is_empty() {
        return Err(format!("line {line}: fmt.Sprintf requires format string"));
    }
    let fmt_str = args[0].as_str(line)?;
    let vals = &args[1..];
    let mut out = String::new();
    let bytes = fmt_str.as_bytes();
    let mut i = 0usize;
    let mut arg_idx = 0usize;

    while i < bytes.len() {
        if bytes[i] != b'%' {
            let ch = fmt_str[i..].chars().next().unwrap();
            out.push(ch);
            i += ch.len_utf8();
            continue;
        }
        i += 1;
        if i >= bytes.len() {
            out.push('%');
            break;
        }
        if bytes[i] == b'%' {
            out.push('%');
            i += 1;
            continue;
        }
        // Optional flags (`+`, `-`, `0`, ` `)
        let mut zero_pad = false;
        let mut plus_sign = false;
        while i < bytes.len() && matches!(bytes[i], b'+' | b'-' | b'0' | b' ' | b'#') {
            if bytes[i] == b'0' {
                zero_pad = true;
            }
            if bytes[i] == b'+' {
                plus_sign = true;
            }
            i += 1;
        }
        // Optional width
        let mut width: usize = 0;
        while i < bytes.len() && bytes[i].is_ascii_digit() {
            width = width.saturating_mul(10).saturating_add((bytes[i] - b'0') as usize);
            i += 1;
        }
        // Optional precision `.N`
        let mut prec: Option<usize> = None;
        if i < bytes.len() && bytes[i] == b'.' {
            i += 1;
            let mut p = 0usize;
            while i < bytes.len() && bytes[i].is_ascii_digit() {
                p = p.saturating_mul(10).saturating_add((bytes[i] - b'0') as usize);
                i += 1;
            }
            prec = Some(p);
        }
        if i >= bytes.len() {
            break;
        }
        let verb = bytes[i] as char;
        i += 1;

        let val = vals
            .get(arg_idx)
            .ok_or_else(|| format!("line {line}: fmt.Sprintf missing argument for '%{verb}'"))?;
        arg_idx += 1;

        let mut formatted = match verb {
            's' | 'v' => val.display(),
            't' => val.as_bool(line)?.to_string(),
            'd' => {
                let n = val.as_i64(line)?;
                if plus_sign && n >= 0 {
                    format!("+{n}")
                } else {
                    n.to_string()
                }
            }
            'x' => format!("{:x}", val.as_i64(line)?),
            'X' => format!("{:X}", val.as_i64(line)?),
            'f' | 'F' | 'g' | 'G' => {
                let f = val.as_f64(line)?;
                let p = prec.unwrap_or(6);
                let raw = if matches!(verb, 'g' | 'G') && prec.is_none() {
                    format!("{f}")
                } else {
                    format!("{f:.p$}")
                };
                if plus_sign && f >= 0.0 && !raw.starts_with('+') {
                    format!("+{raw}")
                } else {
                    raw
                }
            }
            _ => val.display(),
        };
        if width > formatted.len() {
            let pad = if zero_pad { '0' } else { ' ' };
            let prefix_len = width - formatted.len();
            formatted = format!("{}{}", std::iter::repeat(pad).take(prefix_len).collect::<String>(), formatted);
        }
        out.push_str(&formatted);
    }

    Ok(Value::Str(out))
}

fn call_strings_fn(name: &str, args: Vec<Value>, line: usize) -> Result<Value, String> {
    let s0 = args
        .first()
        .ok_or_else(|| format!("line {line}: strings.{name} missing argument"))?;
    match name {
        "ToUpper" => Ok(Value::Str(s0.as_str(line)?.to_uppercase())),
        "ToLower" => Ok(Value::Str(s0.as_str(line)?.to_lowercase())),
        "TrimSpace" => Ok(Value::Str(s0.as_str(line)?.trim().to_string())),
        "Contains" => {
            let sub = args
                .get(1)
                .ok_or_else(|| format!("line {line}: strings.Contains expects 2 args"))?
                .as_str(line)?;
            Ok(Value::Bool(s0.as_str(line)?.contains(&sub)))
        }
        "HasPrefix" => {
            let p = args
                .get(1)
                .ok_or_else(|| format!("line {line}: strings.HasPrefix expects 2 args"))?
                .as_str(line)?;
            Ok(Value::Bool(s0.as_str(line)?.starts_with(&p)))
        }
        "HasSuffix" => {
            let p = args
                .get(1)
                .ok_or_else(|| format!("line {line}: strings.HasSuffix expects 2 args"))?
                .as_str(line)?;
            Ok(Value::Bool(s0.as_str(line)?.ends_with(&p)))
        }
        "Split" => {
            let sep = args
                .get(1)
                .ok_or_else(|| format!("line {line}: strings.Split expects 2 args"))?
                .as_str(line)?;
            let src = s0.as_str(line)?;
            let items: Vec<Value> = if sep.is_empty() {
                src.chars().map(|c| Value::Str(c.to_string())).collect()
            } else {
                src.split(&sep).map(|p| Value::Str(p.to_string())).collect()
            };
            Ok(Value::Slice(Rc::new(RefCell::new(SliceData {
                items,
                elem_ty: Some(TypeExpr::Named("string".to_string())),
            }))))
        }
        "Join" => {
            let sep = args
                .get(1)
                .ok_or_else(|| format!("line {line}: strings.Join expects 2 args"))?
                .as_str(line)?;
            let Value::Slice(sl) = s0 else {
                return Err(format!("line {line}: strings.Join expects []string"));
            };
            let parts: Result<Vec<String>, String> = sl.borrow().items.iter().map(|v| v.as_str(line)).collect();
            Ok(Value::Str(parts?.join(&sep)))
        }
        "ReplaceAll" => {
            let old = args
                .get(1)
                .ok_or_else(|| format!("line {line}: strings.ReplaceAll expects 3 args"))?
                .as_str(line)?;
            let new = args
                .get(2)
                .ok_or_else(|| format!("line {line}: strings.ReplaceAll expects 3 args"))?
                .as_str(line)?;
            Ok(Value::Str(s0.as_str(line)?.replace(&old, &new)))
        }
        _ => Err(format!("line {line}: unknown strings.{name}")),
    }
}
