use crate::abi;
use crate::parser::{BinOp, Expr, ExprKind, FPart, Param, Stmt, StmtKind, Target, UnOp};
use std::cell::RefCell;
use std::collections::{BTreeMap, BTreeSet};
use std::rc::Rc;

#[derive(Clone, Debug)]
pub struct FuncDef {
    pub name: String,
    pub params: Vec<Param>,
    pub body: Vec<Stmt>,
}

#[derive(Clone)]
pub enum Value {
    None,
    Bool(bool),
    Int(i64),
    Float(f64),
    Str(String),
    List(Rc<RefCell<Vec<Value>>>),
    Tuple(Vec<Value>),
    Dict(Rc<RefCell<BTreeMap<DictKey, Value>>>),
    Func(Rc<FuncDef>),
    Builtin(&'static str),
    TfModule,
    BoundMethod(Box<Value>, &'static str),
}

#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum DictKey {
    Int(i64),
    Str(String),
    Bool(bool),
}

impl Value {
    fn truthy(&self) -> bool {
        match self {
            Value::None => false,
            Value::Bool(b) => *b,
            Value::Int(v) => *v != 0,
            Value::Float(v) => *v != 0.0,
            Value::Str(s) => !s.is_empty(),
            Value::List(v) => !v.borrow().is_empty(),
            Value::Tuple(v) => !v.is_empty(),
            Value::Dict(d) => !d.borrow().is_empty(),
            _ => true,
        }
    }

    fn as_f64(&self, line: usize) -> Result<f64, String> {
        match self {
            Value::Int(v) => Ok(*v as f64),
            Value::Float(v) => Ok(*v),
            Value::Bool(b) => Ok(if *b { 1.0 } else { 0.0 }),
            _ => Err(format!("line {line}: expected number")),
        }
    }

    fn as_i64(&self, line: usize) -> Result<i64, String> {
        match self {
            Value::Int(v) => Ok(*v),
            Value::Bool(b) => Ok(if *b { 1 } else { 0 }),
            _ => Err(format!("line {line}: expected integer")),
        }
    }

    fn as_str(&self, line: usize) -> Result<String, String> {
        match self {
            Value::Str(s) => Ok(s.clone()),
            _ => Err(format!("line {line}: expected string")),
        }
    }

    fn as_dict_key(&self, line: usize) -> Result<DictKey, String> {
        match self {
            Value::Int(v) => Ok(DictKey::Int(*v)),
            Value::Str(s) => Ok(DictKey::Str(s.clone())),
            Value::Bool(b) => Ok(DictKey::Bool(*b)),
            _ => Err(format!("line {line}: unhashable dict key")),
        }
    }

    fn display(&self) -> String {
        match self {
            Value::None => "None".to_string(),
            Value::Bool(true) => "True".to_string(),
            Value::Bool(false) => "False".to_string(),
            Value::Int(v) => v.to_string(),
            Value::Float(v) => format!("{v}"),
            Value::Str(s) => s.clone(),
            Value::List(xs) => {
                let parts: Vec<String> = xs.borrow().iter().map(|x| x.display()).collect();
                format!("[{}]", parts.join(", "))
            }
            Value::Tuple(xs) => {
                let parts: Vec<String> = xs.iter().map(|x| x.display()).collect();
                format!("({})", parts.join(", "))
            }
            Value::Dict(_) => "{...}".to_string(),
            Value::Func(f) => format!("<fn {}>", f.name),
            Value::Builtin(n) => format!("<builtin {n}>"),
            Value::TfModule => "<module tf>".to_string(),
            Value::BoundMethod(_, m) => format!("<method {m}>"),
        }
    }

    fn eq_val(&self, other: &Value) -> bool {
        match (self, other) {
            (Value::None, Value::None) => true,
            (Value::Bool(a), Value::Bool(b)) => a == b,
            (Value::Int(a), Value::Int(b)) => a == b,
            (Value::Int(a), Value::Float(b)) => (*a as f64) == *b,
            (Value::Float(a), Value::Int(b)) => *a == (*b as f64),
            (Value::Float(a), Value::Float(b)) => a == b,
            (Value::Str(a), Value::Str(b)) => a == b,
            _ => false,
        }
    }
}

enum Flow {
    None,
    Return(Value),
    Break,
    Continue,
}

struct Scope {
    vars: BTreeMap<String, Value>,
    globals_decl: BTreeSet<String>,
}

pub struct Vm {
    globals: BTreeMap<String, Value>,
}

impl Vm {
    pub fn new() -> Self {
        let mut globals = BTreeMap::new();
        globals.insert("tf".to_string(), Value::TfModule);
        for name in [
            "len", "min", "max", "abs", "round", "int", "float", "str", "bool", "range", "sum",
            "enumerate", "list", "dict",
        ] {
            globals.insert(name.to_string(), Value::Builtin(name));
        }
        Self { globals }
    }

    pub fn exec_top_level(&mut self, stmts: &[Stmt]) -> Result<(), String> {
        match self.exec_block(stmts, None)? {
            Flow::None => Ok(()),
            Flow::Return(_) => Err("return outside function".to_string()),
            Flow::Break => Err("break outside loop".to_string()),
            Flow::Continue => Err("continue outside loop".to_string()),
        }
    }

    pub fn has_func(&self, name: &str) -> bool {
        matches!(self.globals.get(name), Some(Value::Func(_)))
    }

    pub fn call_named(&mut self, name: &str, args: Vec<Value>) -> Result<Value, String> {
        let func = match self.globals.get(name) {
            Some(Value::Func(f)) => f.clone(),
            _ => return Err(format!("missing Python function '{name}'")),
        };
        let call_args = if name == "on_market" && func.params.is_empty() {
            Vec::new()
        } else {
            args
        };
        self.call_func(&func, call_args, Vec::new(), 0)
    }

    fn exec_block(&mut self, stmts: &[Stmt], mut scope: Option<&mut Scope>) -> Result<Flow, String> {
        for stmt in stmts {
            let flow = match scope.as_deref_mut() {
                Some(sc) => self.exec_stmt(stmt, Some(sc))?,
                None => self.exec_stmt(stmt, None)?,
            };
            if !matches!(flow, Flow::None) {
                return Ok(flow);
            }
        }
        Ok(Flow::None)
    }

    fn exec_stmt(&mut self, stmt: &Stmt, mut scope: Option<&mut Scope>) -> Result<Flow, String> {
        let line = stmt.line;
        match &stmt.kind {
            StmtKind::Pass => Ok(Flow::None),
            StmtKind::Import(name) => {
                if name != "tf" {
                    return Err(format!("line {line}: unsupported module '{name}' (only 'import tf' is available in sandbox)"));
                }
                Ok(Flow::None)
            }
            StmtKind::Break => Ok(Flow::Break),
            StmtKind::Continue => Ok(Flow::Continue),
            StmtKind::Global(names) => {
                if let Some(sc) = scope.as_deref_mut() {
                    for n in names {
                        sc.globals_decl.insert(n.clone());
                    }
                }
                Ok(Flow::None)
            }
            StmtKind::Return(expr) => {
                let v = match expr {
                    Some(e) => self.eval_expr(e, scope.as_deref())?,
                    None => Value::None,
                };
                Ok(Flow::Return(v))
            }
            StmtKind::Expr(e) => {
                self.eval_expr(e, scope.as_deref())?;
                Ok(Flow::None)
            }
            StmtKind::Def { name, params, body } => {
                let func = Value::Func(Rc::new(FuncDef {
                    name: name.clone(),
                    params: params.clone(),
                    body: body.clone(),
                }));
                self.set_var(name, func, scope);
                Ok(Flow::None)
            }
            StmtKind::Assign { target, value } => {
                let v = self.eval_expr(value, scope.as_deref())?;
                self.assign_target(target, v, scope)?;
                Ok(Flow::None)
            }
            StmtKind::AugAssign { target, op, value } => {
                let rhs = self.eval_expr(value, scope.as_deref())?;
                let cur = self.read_target(target, scope.as_deref(), line)?;
                let next = self.eval_binop(op, cur, rhs, line)?;
                self.assign_target(target, next, scope)?;
                Ok(Flow::None)
            }
            StmtKind::If { branches, else_body } => {
                for (cond, body) in branches {
                    if self.eval_expr(cond, scope.as_deref())?.truthy() {
                        return self.exec_block(body, scope);
                    }
                }
                self.exec_block(else_body, scope)
            }
            StmtKind::While { cond, body } => {
                let mut guard = 0usize;
                while self.eval_expr(cond, scope.as_deref())?.truthy() {
                    guard += 1;
                    if guard > 1_000_000 {
                        return Err(format!("line {line}: while loop iteration limit exceeded"));
                    }
                    match self.exec_block(body, scope.as_deref_mut())? {
                        Flow::None | Flow::Continue => {}
                        Flow::Break => break,
                        Flow::Return(v) => return Ok(Flow::Return(v)),
                    }
                }
                Ok(Flow::None)
            }
            StmtKind::For { target, iter, body } => {
                let seq = self.eval_expr(iter, scope.as_deref())?;
                let items: Vec<Value> = match seq {
                    Value::List(xs) => xs.borrow().clone(),
                    Value::Tuple(xs) => xs,
                    Value::Str(s) => s.chars().map(|c| Value::Str(c.to_string())).collect(),
                    Value::Dict(d) => d.borrow().keys().map(|k| match k {
                        DictKey::Int(v) => Value::Int(*v),
                        DictKey::Str(s) => Value::Str(s.clone()),
                        DictKey::Bool(b) => Value::Bool(*b),
                    }).collect(),
                    _ => return Err(format!("line {line}: object is not iterable")),
                };
                for item in items {
                    self.assign_target(target, item, scope.as_deref_mut())?;
                    match self.exec_block(body, scope.as_deref_mut())? {
                        Flow::None | Flow::Continue => {}
                        Flow::Break => break,
                        Flow::Return(v) => return Ok(Flow::Return(v)),
                    }
                }
                Ok(Flow::None)
            }
        }
    }

    fn get_var(&self, name: &str, scope: Option<&Scope>, line: usize) -> Result<Value, String> {
        if let Some(sc) = scope {
            if !sc.globals_decl.contains(name) {
                if let Some(v) = sc.vars.get(name) {
                    return Ok(v.clone());
                }
            }
        }
        self.globals
            .get(name)
            .cloned()
            .ok_or_else(|| format!("line {line}: NameError: name '{name}' is not defined"))
    }

    fn set_var(&mut self, name: &str, val: Value, scope: Option<&mut Scope>) {
        if let Some(sc) = scope {
            if !sc.globals_decl.contains(name) {
                sc.vars.insert(name.to_string(), val);
                return;
            }
        }
        self.globals.insert(name.to_string(), val);
    }

    fn read_target(&mut self, target: &Target, scope: Option<&Scope>, line: usize) -> Result<Value, String> {
        match target {
            Target::Var(name) => self.get_var(name, scope, line),
            Target::Index { obj, idx } => {
                let o = self.eval_expr(obj, scope)?;
                let i = self.eval_expr(idx, scope)?;
                self.eval_index(o, i, line)
            }
            _ => Err(format!("line {line}: unsupported target for augmented assignment")),
        }
    }

    fn assign_target(&mut self, target: &Target, val: Value, mut scope: Option<&mut Scope>) -> Result<(), String> {
        match target {
            Target::Var(name) => {
                self.set_var(name, val, scope);
                Ok(())
            }
            Target::Tuple(targets) => {
                let items = match val {
                    Value::Tuple(xs) => xs,
                    Value::List(xs) => xs.borrow().clone(),
                    _ => return Err("cannot unpack non-sequence".to_string()),
                };
                if items.len() != targets.len() {
                    return Err(format!("unpack mismatch: expected {}, got {}", targets.len(), items.len()));
                }
                for (t, v) in targets.iter().zip(items.into_iter()) {
                    self.assign_target(t, v, scope.as_deref_mut())?;
                }
                Ok(())
            }
            Target::Index { obj, idx } => {
                let line = obj.line;
                let o = self.eval_expr(obj, scope.as_deref())?;
                let i = self.eval_expr(idx, scope.as_deref())?;
                match o {
                    Value::List(xs) => {
                        let mut b = xs.borrow_mut();
                        let len = b.len() as i64;
                        let mut k = i.as_i64(line)?;
                        if k < 0 { k += len; }
                        if k < 0 || k >= len {
                            return Err(format!("line {line}: list index out of range"));
                        }
                        b[k as usize] = val;
                        Ok(())
                    }
                    Value::Dict(d) => {
                        let key = i.as_dict_key(line)?;
                        d.borrow_mut().insert(key, val);
                        Ok(())
                    }
                    _ => Err(format!("line {line}: object does not support item assignment")),
                }
            }
            Target::Attr { obj, name } => Err(format!("line {}: attribute assignment '.{name}' unsupported", obj.line)),
        }
    }

    fn eval_expr(&mut self, expr: &Expr, scope: Option<&Scope>) -> Result<Value, String> {
        let line = expr.line;
        match &expr.kind {
            ExprKind::NoneLit => Ok(Value::None),
            ExprKind::Bool(b) => Ok(Value::Bool(*b)),
            ExprKind::Int(v) => Ok(Value::Int(*v)),
            ExprKind::Float(v) => Ok(Value::Float(*v)),
            ExprKind::Str(s) => Ok(Value::Str(s.clone())),
            ExprKind::FStr(parts) => {
                let mut out = String::new();
                for p in parts {
                    match p {
                        FPart::Lit(s) => out.push_str(s),
                        FPart::Expr { expr: e, fmt } => {
                            let v = self.eval_expr(e, scope)?;
                            if let Some(spec) = fmt {
                                out.push_str(&format_spec(&v, spec, line)?);
                            } else {
                                out.push_str(&v.display());
                            }
                        }
                    }
                }
                Ok(Value::Str(out))
            }
            ExprKind::Var(name) => self.get_var(name, scope, line),
            ExprKind::List(items) => {
                let mut out = Vec::with_capacity(items.len());
                for it in items {
                    out.push(self.eval_expr(it, scope)?);
                }
                Ok(Value::List(Rc::new(RefCell::new(out))))
            }
            ExprKind::Tuple(items) => {
                let mut out = Vec::with_capacity(items.len());
                for it in items {
                    out.push(self.eval_expr(it, scope)?);
                }
                Ok(Value::Tuple(out))
            }
            ExprKind::Dict(pairs) => {
                let mut map = BTreeMap::new();
                for (k, v) in pairs {
                    let kv = self.eval_expr(k, scope)?.as_dict_key(line)?;
                    let vv = self.eval_expr(v, scope)?;
                    map.insert(kv, vv);
                }
                Ok(Value::Dict(Rc::new(RefCell::new(map))))
            }
            ExprKind::Unary { op, rhs } => {
                let v = self.eval_expr(rhs, scope)?;
                match op {
                    UnOp::Not => Ok(Value::Bool(!v.truthy())),
                    UnOp::Neg => match v {
                        Value::Int(x) => Ok(Value::Int(-x)),
                        Value::Float(x) => Ok(Value::Float(-x)),
                        _ => Err(format!("line {line}: bad operand for unary '-'")),
                    },
                    UnOp::Pos => match v {
                        Value::Int(x) => Ok(Value::Int(x)),
                        Value::Float(x) => Ok(Value::Float(x)),
                        _ => Err(format!("line {line}: bad operand for unary '+'")),
                    },
                }
            }
            ExprKind::Binary { op: BinOp::And, lhs, rhs } => {
                let l = self.eval_expr(lhs, scope)?;
                if !l.truthy() { Ok(l) } else { self.eval_expr(rhs, scope) }
            }
            ExprKind::Binary { op: BinOp::Or, lhs, rhs } => {
                let l = self.eval_expr(lhs, scope)?;
                if l.truthy() { Ok(l) } else { self.eval_expr(rhs, scope) }
            }
            ExprKind::Binary { op, lhs, rhs } => {
                let l = self.eval_expr(lhs, scope)?;
                let r = self.eval_expr(rhs, scope)?;
                self.eval_binop(op, l, r, line)
            }
            ExprKind::Ternary { cond, then_e, else_e } => {
                if self.eval_expr(cond, scope)?.truthy() {
                    self.eval_expr(then_e, scope)
                } else {
                    self.eval_expr(else_e, scope)
                }
            }
            ExprKind::Index { obj, idx } => {
                let o = self.eval_expr(obj, scope)?;
                let i = self.eval_expr(idx, scope)?;
                self.eval_index(o, i, line)
            }
            ExprKind::Slice { obj, start, end } => {
                let o = self.eval_expr(obj, scope)?;
                let s = match start { Some(e) => Some(self.eval_expr(e, scope)?.as_i64(line)?), None => None };
                let e = match end { Some(ex) => Some(self.eval_expr(ex, scope)?.as_i64(line)?), None => None };
                match o {
                    Value::List(xs) => {
                        let b = xs.borrow();
                        let (lo, hi) = slice_bounds(b.len(), s, e);
                        Ok(Value::List(Rc::new(RefCell::new(b[lo..hi].to_vec()))))
                    }
                    Value::Str(st) => {
                        let cs: Vec<char> = st.chars().collect();
                        let (lo, hi) = slice_bounds(cs.len(), s, e);
                        Ok(Value::Str(cs[lo..hi].iter().collect()))
                    }
                    _ => Err(format!("line {line}: object is not sliceable")),
                }
            }
            ExprKind::Attr { obj, name } => {
                let o = self.eval_expr(obj, scope)?;
                match &o {
                    Value::TfModule => match name.as_str() {
                        "BUY" => Ok(Value::Int(0)),
                        "SELL" => Ok(Value::Int(1)),
                        "SIGNAL_NONE" => Ok(Value::Int(0)),
                        "SIGNAL_BUY" => Ok(Value::Int(1)),
                        "SIGNAL_TAKE_PROFIT" => Ok(Value::Int(2)),
                        "SIGNAL_STOP_LOSS" => Ok(Value::Int(3)),
                        "SIGNAL_ARB_LEG" => Ok(Value::Int(4)),
                        _ => Ok(Value::BoundMethod(Box::new(o), leak_static_tf(name, line)?)),
                    },
                    Value::List(_) => match name.as_str() {
                        "append" => Ok(Value::BoundMethod(Box::new(o), "append")),
                        "pop" => Ok(Value::BoundMethod(Box::new(o), "pop")),
                        "clear" => Ok(Value::BoundMethod(Box::new(o), "clear")),
                        _ => Err(format!("line {line}: list has no attribute '{name}'")),
                    },
                    Value::Dict(_) => match name.as_str() {
                        "get" => Ok(Value::BoundMethod(Box::new(o), "get")),
                        "clear" => Ok(Value::BoundMethod(Box::new(o), "clear")),
                        "keys" => Ok(Value::BoundMethod(Box::new(o), "keys")),
                        _ => Err(format!("line {line}: dict has no attribute '{name}'")),
                    },
                    Value::Str(_) => match name.as_str() {
                        "upper" => Ok(Value::BoundMethod(Box::new(o), "upper")),
                        "lower" => Ok(Value::BoundMethod(Box::new(o), "lower")),
                        "strip" => Ok(Value::BoundMethod(Box::new(o), "strip")),
                        _ => Err(format!("line {line}: str has no attribute '{name}'")),
                    },
                    _ => Err(format!("line {line}: object has no attribute '{name}'")),
                }
            }
            ExprKind::Call { callee, args, kwargs } => {
                let c = self.eval_expr(callee, scope)?;
                let mut eval_args = Vec::with_capacity(args.len());
                for a in args {
                    eval_args.push(self.eval_expr(a, scope)?);
                }
                let mut eval_kwargs = Vec::with_capacity(kwargs.len());
                for (k, v) in kwargs {
                    eval_kwargs.push((k.clone(), self.eval_expr(v, scope)?));
                }
                match c {
                    Value::Func(f) => self.call_func(&f, eval_args, eval_kwargs, line),
                    Value::Builtin(name) => call_builtin(name, eval_args, line),
                    Value::BoundMethod(recv, method) => call_method(*recv, method, eval_args, eval_kwargs, line),
                    _ => Err(format!("line {line}: object is not callable")),
                }
            }
        }
    }

    fn call_func(
        &mut self,
        func: &FuncDef,
        args: Vec<Value>,
        kwargs: Vec<(String, Value)>,
        line: usize,
    ) -> Result<Value, String> {
        let mut sc = Scope {
            vars: BTreeMap::new(),
            globals_decl: BTreeSet::new(),
        };
        if args.len() > func.params.len() {
            return Err(format!("line {line}: {}() takes at most {} arguments, got {}", func.name, func.params.len(), args.len()));
        }
        for (idx, param) in func.params.iter().enumerate() {
            let val = if idx < args.len() {
                args[idx].clone()
            } else if let Some((_, v)) = kwargs.iter().find(|(k, _)| k == &param.name) {
                v.clone()
            } else if let Some(def_expr) = &param.default {
                self.eval_expr(def_expr, None)?
            } else {
                return Err(format!("line {line}: {}() missing required argument '{}'", func.name, param.name));
            };
            sc.vars.insert(param.name.clone(), val);
        }
        match self.exec_block(&func.body, Some(&mut sc))? {
            Flow::None => Ok(Value::None),
            Flow::Return(v) => Ok(v),
            Flow::Break => Err(format!("line {line}: break outside loop")),
            Flow::Continue => Err(format!("line {line}: continue outside loop")),
        }
    }

    fn eval_index(&self, o: Value, i: Value, line: usize) -> Result<Value, String> {
        match o {
            Value::List(xs) => {
                let b = xs.borrow();
                let len = b.len() as i64;
                let mut k = i.as_i64(line)?;
                if k < 0 { k += len; }
                b.get(k as usize).cloned().ok_or_else(|| format!("line {line}: list index out of range"))
            }
            Value::Tuple(xs) => {
                let len = xs.len() as i64;
                let mut k = i.as_i64(line)?;
                if k < 0 { k += len; }
                xs.get(k as usize).cloned().ok_or_else(|| format!("line {line}: tuple index out of range"))
            }
            Value::Dict(d) => {
                let key = i.as_dict_key(line)?;
                d.borrow().get(&key).cloned().ok_or_else(|| format!("line {line}: KeyError"))
            }
            Value::Str(s) => {
                let cs: Vec<char> = s.chars().collect();
                let len = cs.len() as i64;
                let mut k = i.as_i64(line)?;
                if k < 0 { k += len; }
                cs.get(k as usize)
                    .map(|c| Value::Str(c.to_string()))
                    .ok_or_else(|| format!("line {line}: string index out of range"))
            }
            _ => Err(format!("line {line}: object is not subscriptable")),
        }
    }

    fn eval_binop(&self, op: &BinOp, l: Value, r: Value, line: usize) -> Result<Value, String> {
        match op {
            BinOp::Eq => Ok(Value::Bool(l.eq_val(&r))),
            BinOp::Ne => Ok(Value::Bool(!l.eq_val(&r))),
            BinOp::In | BinOp::NotIn => {
                let neg = matches!(op, BinOp::NotIn);
                let found = match (&l, &r) {
                    (Value::Str(sub), Value::Str(s)) => s.contains(sub.as_str()),
                    (_, Value::List(xs)) => xs.borrow().iter().any(|x| x.eq_val(&l)),
                    (_, Value::Tuple(xs)) => xs.iter().any(|x| x.eq_val(&l)),
                    (_, Value::Dict(d)) => {
                        let k = l.as_dict_key(line)?;
                        d.borrow().contains_key(&k)
                    }
                    _ => return Err(format!("line {line}: argument is not iterable")),
                };
                Ok(Value::Bool(if neg { !found } else { found }))
            }
            BinOp::Add => match (l, r) {
                (Value::Int(a), Value::Int(b)) => Ok(Value::Int(a.wrapping_add(b))),
                (Value::Str(a), Value::Str(b)) => Ok(Value::Str(a + &b)),
                (Value::List(a), Value::List(b)) => {
                    let mut v = a.borrow().clone();
                    v.extend(b.borrow().iter().cloned());
                    Ok(Value::List(Rc::new(RefCell::new(v))))
                }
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
            BinOp::Div => {
                let d = r.as_f64(line)?;
                if d == 0.0 { return Err(format!("line {line}: ZeroDivisionError")); }
                Ok(Value::Float(l.as_f64(line)? / d))
            }
            BinOp::FloorDiv => match (l, r) {
                (Value::Int(a), Value::Int(b)) => {
                    if b == 0 { return Err(format!("line {line}: ZeroDivisionError")); }
                    Ok(Value::Int(a.div_euclid(b)))
                }
                (a, b) => {
                    let d = b.as_f64(line)?;
                    if d == 0.0 { return Err(format!("line {line}: ZeroDivisionError")); }
                    Ok(Value::Float((a.as_f64(line)? / d).floor()))
                }
            },
            BinOp::Mod => match (l, r) {
                (Value::Int(a), Value::Int(b)) => {
                    if b == 0 { return Err(format!("line {line}: ZeroDivisionError")); }
                    Ok(Value::Int(a.rem_euclid(b)))
                }
                (a, b) => {
                    let d = b.as_f64(line)?;
                    if d == 0.0 { return Err(format!("line {line}: ZeroDivisionError")); }
                    Ok(Value::Float(a.as_f64(line)? % d))
                }
            },
            BinOp::Pow => match (l, r) {
                (Value::Int(a), Value::Int(b)) if b >= 0 => Ok(Value::Int(a.pow(b as u32))),
                (a, b) => Ok(Value::Float(a.as_f64(line)?.powf(b.as_f64(line)?))),
            },
            BinOp::Lt | BinOp::Le | BinOp::Gt | BinOp::Ge => {
                let ord = match (&l, &r) {
                    (Value::Int(a), Value::Int(b)) => a.cmp(b),
                    (Value::Str(a), Value::Str(b)) => a.cmp(b),
                    _ => {
                        let a = l.as_f64(line)?;
                        let b = r.as_f64(line)?;
                        a.partial_cmp(&b).ok_or_else(|| format!("line {line}: NaN comparison"))?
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
}

fn slice_bounds(len: usize, start: Option<i64>, end: Option<i64>) -> (usize, usize) {
    let n = len as i64;
    let clamp = |v: i64| -> usize {
        let x = if v < 0 { n + v } else { v };
        x.clamp(0, n) as usize
    };
    let lo = start.map(clamp).unwrap_or(0);
    let hi = end.map(clamp).unwrap_or(len);
    (lo, hi.max(lo))
}

fn format_spec(val: &Value, spec: &str, line: usize) -> Result<String, String> {
    if let Some(rest) = spec.strip_prefix('.') {
        if let Some(prec_str) = rest.strip_suffix('f') {
            let prec: usize = prec_str.parse().map_err(|_| format!("line {line}: invalid format spec '{spec}'"))?;
            let num = val.as_f64(line)?;
            return Ok(format!("{num:.prec$}"));
        }
    }
    Ok(val.display())
}

fn call_builtin(name: &str, args: Vec<Value>, line: usize) -> Result<Value, String> {
    match name {
        "len" => {
            if args.len() != 1 { return Err(format!("line {line}: len() expects 1 arg")); }
            let n = match &args[0] {
                Value::List(xs) => xs.borrow().len(),
                Value::Tuple(xs) => xs.len(),
                Value::Dict(d) => d.borrow().len(),
                Value::Str(s) => s.len(),
                _ => return Err(format!("line {line}: object has no len()")),
            };
            Ok(Value::Int(n as i64))
        }
        "abs" => {
            if args.len() != 1 { return Err(format!("line {line}: abs() expects 1 arg")); }
            match &args[0] {
                Value::Int(v) => Ok(Value::Int(v.abs())),
                Value::Float(v) => Ok(Value::Float(v.abs())),
                _ => Err(format!("line {line}: abs() expects number")),
            }
        }
        "round" => {
            if args.is_empty() || args.len() > 2 { return Err(format!("line {line}: round() expects 1 or 2 args")); }
            let v = args[0].as_f64(line)?;
            if args.len() == 1 {
                Ok(Value::Int(v.round() as i64))
            } else {
                let d = args[1].as_i64(line)?.clamp(0, 12) as i32;
                let factor = 10f64.powi(d);
                Ok(Value::Float((v * factor).round() / factor))
            }
        }
        "int" => {
            if args.is_empty() { return Ok(Value::Int(0)); }
            match &args[0] {
                Value::Int(v) => Ok(Value::Int(*v)),
                Value::Float(v) => Ok(Value::Int(*v as i64)),
                Value::Bool(b) => Ok(Value::Int(if *b { 1 } else { 0 })),
                Value::Str(s) => s.trim().parse::<i64>().map(Value::Int).map_err(|_| format!("line {line}: invalid int '{s}'")),
                _ => Err(format!("line {line}: cannot convert to int")),
            }
        }
        "float" => {
            if args.is_empty() { return Ok(Value::Float(0.0)); }
            match &args[0] {
                Value::Int(v) => Ok(Value::Float(*v as f64)),
                Value::Float(v) => Ok(Value::Float(*v)),
                Value::Bool(b) => Ok(Value::Float(if *b { 1.0 } else { 0.0 })),
                Value::Str(s) => s.trim().parse::<f64>().map(Value::Float).map_err(|_| format!("line {line}: invalid float '{s}'")),
                _ => Err(format!("line {line}: cannot convert to float")),
            }
        }
        "str" => Ok(Value::Str(if args.is_empty() { String::new() } else { args[0].display() })),
        "bool" => Ok(Value::Bool(!args.is_empty() && args[0].truthy())),
        "list" => {
            if args.is_empty() { return Ok(Value::List(Rc::new(RefCell::new(Vec::new())))); }
            match &args[0] {
                Value::List(xs) => Ok(Value::List(Rc::new(RefCell::new(xs.borrow().clone())))),
                Value::Tuple(xs) => Ok(Value::List(Rc::new(RefCell::new(xs.clone())))),
                _ => Err(format!("line {line}: object is not iterable")),
            }
        }
        "dict" => Ok(Value::Dict(Rc::new(RefCell::new(BTreeMap::new())))),
        "range" => {
            let (start, stop, step) = match args.len() {
                1 => (0, args[0].as_i64(line)?, 1),
                2 => (args[0].as_i64(line)?, args[1].as_i64(line)?, 1),
                3 => (args[0].as_i64(line)?, args[1].as_i64(line)?, args[2].as_i64(line)?),
                _ => return Err(format!("line {line}: range() takes 1..3 arguments")),
            };
            if step == 0 { return Err(format!("line {line}: range() step must not be 0")); }
            let mut out = Vec::new();
            let mut cur = start;
            while (step > 0 && cur < stop) || (step < 0 && cur > stop) {
                out.push(Value::Int(cur));
                if out.len() > 1_000_000 { return Err(format!("line {line}: range() too large")); }
                cur += step;
            }
            Ok(Value::List(Rc::new(RefCell::new(out))))
        }
        "enumerate" => {
            if args.len() != 1 { return Err(format!("line {line}: enumerate() takes 1 arg")); }
            let xs = match &args[0] {
                Value::List(l) => l.borrow().clone(),
                Value::Tuple(t) => t.clone(),
                _ => return Err(format!("line {line}: enumerate() expects sequence")),
            };
            let pairs = xs.into_iter().enumerate().map(|(i, v)| Value::Tuple(vec![Value::Int(i as i64), v])).collect();
            Ok(Value::List(Rc::new(RefCell::new(pairs))))
        }
        "sum" => {
            if args.len() != 1 { return Err(format!("line {line}: sum() takes 1 arg")); }
            let xs = match &args[0] {
                Value::List(l) => l.borrow().clone(),
                Value::Tuple(t) => t.clone(),
                _ => return Err(format!("line {line}: sum() expects sequence")),
            };
            let mut is_float = false;
            let mut si = 0i64;
            let mut sf = 0.0f64;
            for x in xs {
                match x {
                    Value::Int(v) if !is_float => si += v,
                    Value::Int(v) => sf += v as f64,
                    Value::Float(v) => {
                        if !is_float { sf = si as f64; is_float = true; }
                        sf += v;
                    }
                    _ => return Err(format!("line {line}: sum() expects numbers")),
                }
            }
            Ok(if is_float { Value::Float(sf) } else { Value::Int(si) })
        }
        "min" | "max" => {
            let take_max = name == "max";
            let items: Vec<Value> = if args.len() == 1 {
                match &args[0] {
                    Value::List(l) => l.borrow().clone(),
                    Value::Tuple(t) => t.clone(),
                    _ => return Err(format!("line {line}: {name}() expects iterable or 2+ args")),
                }
            } else {
                args
            };
            if items.is_empty() { return Err(format!("line {line}: {name}() arg is an empty sequence")); }
            let mut best = items[0].clone();
            for cand in items.into_iter().skip(1) {
                let a = best.as_f64(line)?;
                let b = cand.as_f64(line)?;
                if (take_max && b > a) || (!take_max && b < a) {
                    best = cand;
                }
            }
            Ok(best)
        }
        _ => Err(format!("line {line}: unknown builtin '{name}'")),
    }
}

fn call_method(
    recv: Value,
    method: &str,
    args: Vec<Value>,
    kwargs: Vec<(String, Value)>,
    line: usize,
) -> Result<Value, String> {
    match recv {
        Value::TfModule => call_tf(method, args, kwargs, line),
        Value::List(xs) => match method {
            "append" => {
                if args.len() != 1 { return Err(format!("line {line}: append() takes 1 arg")); }
                xs.borrow_mut().push(args[0].clone());
                Ok(Value::None)
            }
            "pop" => {
                let val = if args.is_empty() {
                    xs.borrow_mut().pop()
                } else {
                    let idx = args[0].as_i64(line)?;
                    let mut b = xs.borrow_mut();
                    let pos = if idx < 0 { (b.len() as i64 + idx) as usize } else { idx as usize };
                    if pos < b.len() { Some(b.remove(pos)) } else { None }
                };
                val.ok_or_else(|| format!("line {line}: pop from empty list"))
            }
            "clear" => {
                xs.borrow_mut().clear();
                Ok(Value::None)
            }
            _ => Err(format!("line {line}: unknown list method '{method}'")),
        },
        Value::Dict(d) => match method {
            "get" => {
                if args.is_empty() || args.len() > 2 { return Err(format!("line {line}: dict.get() takes 1 or 2 args")); }
                let key = args[0].as_dict_key(line)?;
                Ok(d.borrow().get(&key).cloned().unwrap_or_else(|| args.get(1).cloned().unwrap_or(Value::None)))
            }
            "clear" => {
                d.borrow_mut().clear();
                Ok(Value::None)
            }
            "keys" => {
                let ks = d.borrow().keys().map(|k| match k {
                    DictKey::Int(v) => Value::Int(*v),
                    DictKey::Str(s) => Value::Str(s.clone()),
                    DictKey::Bool(b) => Value::Bool(*b),
                }).collect();
                Ok(Value::List(Rc::new(RefCell::new(ks))))
            }
            _ => Err(format!("line {line}: unknown dict method '{method}'")),
        },
        Value::Str(s) => match method {
            "upper" => Ok(Value::Str(s.to_uppercase())),
            "lower" => Ok(Value::Str(s.to_lowercase())),
            "strip" => Ok(Value::Str(s.trim().to_string())),
            _ => Err(format!("line {line}: unknown str method '{method}'")),
        },
        _ => Err(format!("line {line}: invalid method target")),
    }
}

fn leak_static_tf(name: &str, line: usize) -> Result<&'static str, String> {
    match name {
        "instrument_count" => Ok("instrument_count"),
        "target_instrument" => Ok("target_instrument"),
        "find_instrument" => Ok("find_instrument"),
        "instrument_price_scale" => Ok("instrument_price_scale"),
        "instrument_qty_scale" => Ok("instrument_qty_scale"),
        "instrument_quote_scale" => Ok("instrument_quote_scale"),
        "instrument_price_tick_atoms" => Ok("instrument_price_tick_atoms"),
        "instrument_qty_step_atoms" => Ok("instrument_qty_step_atoms"),
        "fee_ppm" => Ok("fee_ppm"),
        "maker_fee_ppm" => Ok("maker_fee_ppm"),
        "param" => Ok("param"),
        "param_str" => Ok("param_str"),
        "param_raw" => Ok("param_raw"),
        "param_int" => Ok("param_int"),
        "param_i64" => Ok("param_i64"),
        "param_float" => Ok("param_float"),
        "param_f64" => Ok("param_f64"),
        "param_duration_ns" => Ok("param_duration_ns"),
        "param_ppm" => Ok("param_ppm"),
        "now_ns" => Ok("now_ns"),
        "ordinal" => Ok("ordinal"),
        "book_available" => Ok("book_available"),
        "best_bid" => Ok("best_bid"),
        "best_ask" => Ok("best_ask"),
        "best_bid_qty" => Ok("best_bid_qty"),
        "best_ask_qty" => Ok("best_ask_qty"),
        "best_bid_atoms" => Ok("best_bid_atoms"),
        "best_ask_atoms" => Ok("best_ask_atoms"),
        "best_bid_qty_atoms" => Ok("best_bid_qty_atoms"),
        "best_ask_qty_atoms" => Ok("best_ask_qty_atoms"),
        "buys_allowed" => Ok("buys_allowed"),
        "sells_allowed" => Ok("sells_allowed"),
        "available" => Ok("available"),
        "available_atoms" => Ok("available_atoms"),
        "cost_basis" => Ok("cost_basis"),
        "open_order_count" => Ok("open_order_count"),
        "open_order_id" => Ok("open_order_id"),
        "open_order_side" => Ok("open_order_side"),
        "open_order_instrument" => Ok("open_order_instrument"),
        "open_order_price" => Ok("open_order_price"),
        "open_order_qty" => Ok("open_order_qty"),
        "place_market" => Ok("place_market"),
        "place_market_atoms" => Ok("place_market_atoms"),
        "place_limit" => Ok("place_limit"),
        "place_limit_atoms" => Ok("place_limit_atoms"),
        "buy_market" => Ok("buy_market"),
        "sell_market" => Ok("sell_market"),
        "buy_limit" => Ok("buy_limit"),
        "sell_limit" => Ok("sell_limit"),
        "cancel" => Ok("cancel"),
        "notice" => Ok("notice"),
        "set_status" => Ok("set_status"),
        "fail" => Ok("fail"),
        _ => Err(format!("line {line}: module 'tf' has no attribute '{name}'")),
    }
}

fn call_tf(method: &str, args: Vec<Value>, kwargs: Vec<(String, Value)>, line: usize) -> Result<Value, String> {
    let kw = |name: &str| kwargs.iter().find(|(k, _)| k == name).map(|(_, v)| v.clone());
    match method {
        "instrument_count" => Ok(Value::Int(unsafe { abi::tf_instrument_count() } as i64)),
        "target_instrument" => Ok(Value::Int(unsafe { abi::tf_target_instrument() } as i64)),
        "find_instrument" => {
            let sym = args.first().ok_or_else(|| format!("line {line}: missing symbol"))?.as_str(line)?;
            let b = sym.as_bytes();
            Ok(Value::Int(unsafe { abi::tf_find_instrument(b.as_ptr() as i32, b.len() as i32) } as i64))
        }
        "instrument_price_scale" => Ok(Value::Int(unsafe { abi::tf_instrument_price_scale(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) })),
        "instrument_qty_scale" => Ok(Value::Int(unsafe { abi::tf_instrument_qty_scale(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) })),
        "instrument_quote_scale" => Ok(Value::Int(unsafe { abi::tf_instrument_quote_scale(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) })),
        "instrument_price_tick_atoms" => Ok(Value::Int(unsafe { abi::tf_instrument_price_tick_atoms(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) })),
        "instrument_qty_step_atoms" => Ok(Value::Int(unsafe { abi::tf_instrument_qty_step_atoms(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) })),
        "fee_ppm" => Ok(Value::Int(unsafe { abi::tf_fee_ppm() })),
        "maker_fee_ppm" => Ok(Value::Int(unsafe { abi::tf_maker_fee_ppm() })),

        "param" | "param_str" | "param_raw" => {
            let key = args.first().ok_or_else(|| format!("line {line}: missing param key"))?.as_str(line)?;
            let default = args.get(1).cloned().or_else(|| kw("default"));
            let kb = key.as_bytes();
            let len = unsafe { abi::tf_param_raw(kb.as_ptr() as i32, kb.len() as i32, 0, 0) };
            if len < 0 {
                return match default {
                    Some(d) => Ok(d),
                    None => Err(format!("line {line}: required parameter '{key}' is missing")),
                };
            }
            let mut buf = vec![0u8; len as usize];
            unsafe { abi::tf_param_raw(kb.as_ptr() as i32, kb.len() as i32, buf.as_mut_ptr() as i32, len) };
            let s = String::from_utf8(buf).map_err(|_| format!("line {line}: invalid UTF-8 in param '{key}'"))?;
            Ok(Value::Str(s))
        }
        "param_int" | "param_i64" => {
            let key = args.first().ok_or_else(|| format!("line {line}: missing param key"))?.as_str(line)?;
            let kb = key.as_bytes();
            if args.len() < 2 && kw("default").is_none() {
                if unsafe { abi::tf_param_raw(kb.as_ptr() as i32, kb.len() as i32, 0, 0) } < 0 {
                    return Err(format!("line {line}: required parameter '{key}' is missing"));
                }
            }
            let def = args.get(1).or_else(|| kw("default").as_ref().map(|_| &Value::None));
            let def_v = if let Some(v) = args.get(1).cloned().or_else(|| kw("default")) { v.as_i64(line)? } else { let _ = def; 0 };
            Ok(Value::Int(unsafe { abi::tf_param_i64(kb.as_ptr() as i32, kb.len() as i32, def_v) }))
        }
        "param_float" | "param_f64" => {
            let key = args.first().ok_or_else(|| format!("line {line}: missing param key"))?.as_str(line)?;
            let kb = key.as_bytes();
            let def = args.get(1).cloned().or_else(|| kw("default"));
            if def.is_none() && unsafe { abi::tf_param_raw(kb.as_ptr() as i32, kb.len() as i32, 0, 0) } < 0 {
                return Err(format!("line {line}: required parameter '{key}' is missing"));
            }
            let def_v = match def { Some(v) => v.as_f64(line)?, None => 0.0 };
            Ok(Value::Float(unsafe { abi::tf_param_f64(kb.as_ptr() as i32, kb.len() as i32, def_v) }))
        }
        "param_duration_ns" => {
            let key = args.first().ok_or_else(|| format!("line {line}: missing param key"))?.as_str(line)?;
            let kb = key.as_bytes();
            let def = args.get(1).cloned().or_else(|| kw("default"));
            if def.is_none() && unsafe { abi::tf_param_raw(kb.as_ptr() as i32, kb.len() as i32, 0, 0) } < 0 {
                return Err(format!("line {line}: required parameter '{key}' is missing"));
            }
            let def_v = match def { Some(v) => v.as_i64(line)?, None => 0 };
            Ok(Value::Int(unsafe { abi::tf_param_duration_ns(kb.as_ptr() as i32, kb.len() as i32, def_v) }))
        }
        "param_ppm" => {
            let key = args.first().ok_or_else(|| format!("line {line}: missing param key"))?.as_str(line)?;
            let kb = key.as_bytes();
            let def = args.get(1).cloned().or_else(|| kw("default"));
            if def.is_none() && unsafe { abi::tf_param_raw(kb.as_ptr() as i32, kb.len() as i32, 0, 0) } < 0 {
                return Err(format!("line {line}: required parameter '{key}' is missing"));
            }
            let def_v = match def { Some(v) => v.as_i64(line)?, None => 0 };
            Ok(Value::Int(unsafe { abi::tf_param_ppm(kb.as_ptr() as i32, kb.len() as i32, def_v) }))
        }

        "now_ns" => Ok(Value::Int(unsafe { abi::tf_now_ns() })),
        "ordinal" => Ok(Value::Int(unsafe { abi::tf_ordinal() })),
        "book_available" => {
            let inst = args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32;
            Ok(Value::Bool(unsafe { abi::tf_book_available(inst) } != 0))
        }
        "best_bid" => {
            let inst = args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32;
            Ok(Value::Float(unsafe { abi::tf_best_bid_f64(inst) }))
        }
        "best_ask" => {
            let inst = args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32;
            Ok(Value::Float(unsafe { abi::tf_best_ask_f64(inst) }))
        }
        "best_bid_qty" => {
            let inst = args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32;
            Ok(Value::Float(unsafe { abi::tf_best_bid_qty_f64(inst) }))
        }
        "best_ask_qty" => {
            let inst = args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32;
            Ok(Value::Float(unsafe { abi::tf_best_ask_qty_f64(inst) }))
        }
        "best_bid_atoms" => {
            let inst = args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32;
            Ok(Value::Int(unsafe { abi::tf_best_bid_atoms(inst) }))
        }
        "best_ask_atoms" => {
            let inst = args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32;
            Ok(Value::Int(unsafe { abi::tf_best_ask_atoms(inst) }))
        }
        "best_bid_qty_atoms" => {
            let inst = args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32;
            Ok(Value::Int(unsafe { abi::tf_best_bid_qty_atoms(inst) }))
        }
        "best_ask_qty_atoms" => {
            let inst = args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32;
            Ok(Value::Int(unsafe { abi::tf_best_ask_qty_atoms(inst) }))
        }

        "buys_allowed" => Ok(Value::Bool(unsafe { abi::tf_buys_allowed() } != 0)),
        "sells_allowed" => Ok(Value::Bool(unsafe { abi::tf_sells_allowed() } != 0)),
        "available" => {
            let asset = args.first().ok_or_else(|| format!("line {line}: missing asset"))?.as_str(line)?;
            let b = asset.as_bytes();
            Ok(Value::Float(unsafe { abi::tf_asset_available_f64(b.as_ptr() as i32, b.len() as i32) }))
        }
        "available_atoms" => {
            let asset = args.first().ok_or_else(|| format!("line {line}: missing asset"))?.as_str(line)?;
            let b = asset.as_bytes();
            Ok(Value::Int(unsafe { abi::tf_asset_available_atoms(b.as_ptr() as i32, b.len() as i32) }))
        }
        "cost_basis" => {
            let asset = args.first().ok_or_else(|| format!("line {line}: missing asset"))?.as_str(line)?;
            let b = asset.as_bytes();
            Ok(Value::Float(unsafe { abi::tf_asset_cost_basis_f64(b.as_ptr() as i32, b.len() as i32) }))
        }

        "open_order_count" => Ok(Value::Int(unsafe { abi::tf_open_order_count() } as i64)),
        "open_order_id" => Ok(Value::Int(unsafe { abi::tf_open_order_id(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) })),
        "open_order_side" => Ok(Value::Int(unsafe { abi::tf_open_order_side(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) } as i64)),
        "open_order_instrument" => Ok(Value::Int(unsafe { abi::tf_open_order_instrument(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) } as i64)),
        "open_order_price" => Ok(Value::Float(unsafe { abi::tf_open_order_price_f64(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) })),
        "open_order_qty" => Ok(Value::Float(unsafe { abi::tf_open_order_qty_f64(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) })),

        "place_market" => {
            if args.len() < 4 { return Err(format!("line {line}: place_market(inst, side, qty, max_spend, signal=0)")); }
            let inst = args[0].as_i64(line)? as i32;
            let side = args[1].as_i64(line)? as i32;
            let qty = args[2].as_f64(line)?;
            let max_spend = args[3].as_f64(line)?;
            let sig = args.get(4).cloned().or_else(|| kw("signal")).map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32;
            Ok(Value::Int(unsafe { abi::tf_place_market_f64(inst, side, qty, max_spend, sig) }))
        }
        "place_market_atoms" => {
            if args.len() < 4 { return Err(format!("line {line}: place_market_atoms(inst, side, qty_atoms, max_spend_atoms, signal=0)")); }
            let inst = args[0].as_i64(line)? as i32;
            let side = args[1].as_i64(line)? as i32;
            let qty = args[2].as_i64(line)?;
            let max_spend = args[3].as_i64(line)?;
            let sig = args.get(4).cloned().or_else(|| kw("signal")).map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32;
            Ok(Value::Int(unsafe { abi::tf_place_market_atoms(inst, side, qty, max_spend, sig) }))
        }
        "place_limit" => {
            if args.len() < 4 { return Err(format!("line {line}: place_limit(inst, side, qty, price, post_only=True, signal=0)")); }
            let inst = args[0].as_i64(line)? as i32;
            let side = args[1].as_i64(line)? as i32;
            let qty = args[2].as_f64(line)?;
            let price = args[3].as_f64(line)?;
            let post_only = args.get(4).cloned().or_else(|| kw("post_only")).map(|v| v.truthy()).unwrap_or(true);
            let sig = args.get(5).cloned().or_else(|| kw("signal")).map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32;
            Ok(Value::Int(unsafe { abi::tf_place_limit_f64(inst, side, qty, price, if post_only { 1 } else { 0 }, sig) }))
        }
        "place_limit_atoms" => {
            if args.len() < 4 { return Err(format!("line {line}: place_limit_atoms(inst, side, qty_atoms, price_atoms, post_only=True, signal=0)")); }
            let inst = args[0].as_i64(line)? as i32;
            let side = args[1].as_i64(line)? as i32;
            let qty = args[2].as_i64(line)?;
            let price = args[3].as_i64(line)?;
            let post_only = args.get(4).cloned().or_else(|| kw("post_only")).map(|v| v.truthy()).unwrap_or(true);
            let sig = args.get(5).cloned().or_else(|| kw("signal")).map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32;
            Ok(Value::Int(unsafe { abi::tf_place_limit_atoms(inst, side, qty, price, if post_only { 1 } else { 0 }, sig) }))
        }
        "buy_market" => {
            if args.len() < 3 { return Err(format!("line {line}: buy_market(inst, qty, max_spend, signal=1)")); }
            let inst = args[0].as_i64(line)? as i32;
            let qty = args[1].as_f64(line)?;
            let max_spend = args[2].as_f64(line)?;
            let sig = args.get(3).cloned().or_else(|| kw("signal")).map(|v| v.as_i64(line)).transpose()?.unwrap_or(1) as i32;
            Ok(Value::Int(unsafe { abi::tf_place_market_f64(inst, 0, qty, max_spend, sig) }))
        }
        "sell_market" => {
            if args.len() < 2 { return Err(format!("line {line}: sell_market(inst, qty, signal=2)")); }
            let inst = args[0].as_i64(line)? as i32;
            let qty = args[1].as_f64(line)?;
            let sig = args.get(2).cloned().or_else(|| kw("signal")).map(|v| v.as_i64(line)).transpose()?.unwrap_or(2) as i32;
            Ok(Value::Int(unsafe { abi::tf_place_market_f64(inst, 1, qty, 0.0, sig) }))
        }
        "buy_limit" => {
            if args.len() < 3 { return Err(format!("line {line}: buy_limit(inst, qty, price, post_only=True, signal=1)")); }
            let inst = args[0].as_i64(line)? as i32;
            let qty = args[1].as_f64(line)?;
            let price = args[2].as_f64(line)?;
            let post_only = args.get(3).cloned().or_else(|| kw("post_only")).map(|v| v.truthy()).unwrap_or(true);
            let sig = args.get(4).cloned().or_else(|| kw("signal")).map(|v| v.as_i64(line)).transpose()?.unwrap_or(1) as i32;
            Ok(Value::Int(unsafe { abi::tf_place_limit_f64(inst, 0, qty, price, if post_only { 1 } else { 0 }, sig) }))
        }
        "sell_limit" => {
            if args.len() < 3 { return Err(format!("line {line}: sell_limit(inst, qty, price, post_only=True, signal=2)")); }
            let inst = args[0].as_i64(line)? as i32;
            let qty = args[1].as_f64(line)?;
            let price = args[2].as_f64(line)?;
            let post_only = args.get(3).cloned().or_else(|| kw("post_only")).map(|v| v.truthy()).unwrap_or(true);
            let sig = args.get(4).cloned().or_else(|| kw("signal")).map(|v| v.as_i64(line)).transpose()?.unwrap_or(2) as i32;
            Ok(Value::Int(unsafe { abi::tf_place_limit_f64(inst, 1, qty, price, if post_only { 1 } else { 0 }, sig) }))
        }
        "cancel" => {
            let oid = args.first().ok_or_else(|| format!("line {line}: missing order_id"))?.as_i64(line)?;
            Ok(Value::Bool(unsafe { abi::tf_cancel_order(oid) } != 0))
        }
        "notice" => {
            let msg = args.first().ok_or_else(|| format!("line {line}: missing notice text"))?.display();
            let b = msg.as_bytes();
            Ok(Value::Int(unsafe { abi::tf_notice(b.as_ptr() as i32, b.len() as i32) } as i64))
        }
        "set_status" => {
            let msg = args.first().ok_or_else(|| format!("line {line}: missing status text"))?.display();
            let b = msg.as_bytes();
            Ok(Value::Int(unsafe { abi::tf_set_status(b.as_ptr() as i32, b.len() as i32) } as i64))
        }
        "fail" => {
            let msg = args.first().map(|v| v.display()).unwrap_or_else(|| "strategy failed".to_string());
            Err(format!("line {line}: {msg}"))
        }
        _ => Err(format!("line {line}: unknown tf.{method}")),
    }
}
