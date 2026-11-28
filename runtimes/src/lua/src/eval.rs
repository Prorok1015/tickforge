use crate::abi;
use crate::parser::{BinOp, Expr, ExprKind, LValue, Stmt, StmtKind, TableField, UnOp};
use std::cell::RefCell;
use std::collections::BTreeMap;
use std::rc::Rc;

#[derive(Clone)]
pub struct FuncDef {
    pub name: String,
    pub params: Vec<String>,
    pub body: Vec<Stmt>,
}

#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum TableKey {
    Int(i64),
    Str(String),
}

#[derive(Clone)]
pub enum Value {
    Nil,
    Bool(bool),
    Num(f64),
    Str(String),
    Table(Rc<RefCell<BTreeMap<TableKey, Value>>>),
    Func(Rc<FuncDef>),
    Native(&'static str),
}

impl Value {
    fn truthy(&self) -> bool {
        !matches!(self, Value::Nil | Value::Bool(false))
    }
    fn as_f64(&self, line: usize) -> Result<f64, String> {
        match self {
            Value::Num(v) => Ok(*v),
            Value::Str(s) => s.trim().parse::<f64>().map_err(|_| format!("line {line}: expected number")),
            _ => Err(format!("line {line}: expected number")),
        }
    }
    fn as_i64(&self, line: usize) -> Result<i64, String> {
        Ok(self.as_f64(line)? as i64)
    }
    fn as_str(&self, line: usize) -> Result<String, String> {
        match self {
            Value::Str(s) => Ok(s.clone()),
            Value::Num(v) => Ok(format!("{v}")),
            _ => Err(format!("line {line}: expected string")),
        }
    }
    fn display(&self) -> String {
        match self {
            Value::Nil => "nil".to_string(),
            Value::Bool(b) => b.to_string(),
            Value::Num(v) => format!("{v}"),
            Value::Str(s) => s.clone(),
            Value::Table(_) => "table".to_string(),
            Value::Func(f) => format!("function: {}", f.name),
            Value::Native(n) => format!("function: {n}"),
        }
    }
    fn eq_val(&self, other: &Value) -> bool {
        match (self, other) {
            (Value::Nil, Value::Nil) => true,
            (Value::Bool(a), Value::Bool(b)) => a == b,
            (Value::Num(a), Value::Num(b)) => a == b,
            (Value::Str(a), Value::Str(b)) => a == b,
            _ => false,
        }
    }
}

enum Flow { None, Break, Return(Vec<Value>) }

pub struct Vm {
    globals: BTreeMap<String, Value>,
}

impl Vm {
    pub fn new() -> Self {
        let mut globals = BTreeMap::new();
        // tf table
        let mut tf_tbl = BTreeMap::new();
        for name in [
            "instrument_count", "target_instrument", "find_instrument",
            "instrument_price_scale", "instrument_qty_scale", "instrument_quote_scale",
            "instrument_price_tick_atoms", "instrument_qty_step_atoms", "fee_ppm", "maker_fee_ppm",
            "param", "param_str", "param_raw", "param_int", "param_i64", "param_float", "param_f64",
            "param_duration_ns", "param_ppm", "now_ns", "ordinal", "book_available",
            "best_bid", "best_ask", "best_bid_qty", "best_ask_qty",
            "best_bid_atoms", "best_ask_atoms", "best_bid_qty_atoms", "best_ask_qty_atoms",
            "buys_allowed", "sells_allowed", "available", "available_atoms", "cost_basis",
            "open_order_count", "open_order_id", "open_order_side", "open_order_instrument",
            "open_order_price", "open_order_qty",
            "place_market", "place_market_atoms", "place_limit", "place_limit_atoms",
            "buy_market", "sell_market", "buy_limit", "sell_limit",
            "cancel", "notice", "set_status", "fail",
        ] {
            tf_tbl.insert(TableKey::Str(name.to_string()), Value::Native(name));
        }
        tf_tbl.insert(TableKey::Str("BUY".to_string()), Value::Num(0.0));
        tf_tbl.insert(TableKey::Str("SELL".to_string()), Value::Num(1.0));
        tf_tbl.insert(TableKey::Str("SIGNAL_NONE".to_string()), Value::Num(0.0));
        tf_tbl.insert(TableKey::Str("SIGNAL_BUY".to_string()), Value::Num(1.0));
        tf_tbl.insert(TableKey::Str("SIGNAL_TAKE_PROFIT".to_string()), Value::Num(2.0));
        tf_tbl.insert(TableKey::Str("SIGNAL_STOP_LOSS".to_string()), Value::Num(3.0));
        tf_tbl.insert(TableKey::Str("SIGNAL_ARB_LEG".to_string()), Value::Num(4.0));
        globals.insert("tf".to_string(), Value::Table(Rc::new(RefCell::new(tf_tbl))));

        let mut math_tbl = BTreeMap::new();
        for name in ["abs", "min", "max", "floor", "ceil"] {
            math_tbl.insert(TableKey::Str(name.to_string()), Value::Native(match name {
                "abs" => "math.abs",
                "min" => "math.min",
                "max" => "math.max",
                "floor" => "math.floor",
                _ => "math.ceil",
            }));
        }
        globals.insert("math".to_string(), Value::Table(Rc::new(RefCell::new(math_tbl))));

        let mut tbl_mod = BTreeMap::new();
        tbl_mod.insert(TableKey::Str("insert".to_string()), Value::Native("table.insert"));
        tbl_mod.insert(TableKey::Str("remove".to_string()), Value::Native("table.remove"));
        globals.insert("table".to_string(), Value::Table(Rc::new(RefCell::new(tbl_mod))));

        globals.insert("tonumber".to_string(), Value::Native("tonumber"));
        globals.insert("tostring".to_string(), Value::Native("tostring"));
        globals.insert("type".to_string(), Value::Native("type"));
        Self { globals }
    }

    pub fn exec_chunk(&mut self, stmts: &[Stmt]) -> Result<(), String> {
        let mut locals = Vec::new();
        match self.exec_block(stmts, &mut locals)? {
            Flow::None | Flow::Return(_) => Ok(()),
            Flow::Break => Err("break outside loop".to_string()),
        }
    }

    pub fn has_func(&self, name: &str) -> bool {
        matches!(self.globals.get(name), Some(Value::Func(_)))
    }

    pub fn call_named(&mut self, name: &str, args: Vec<Value>) -> Result<Value, String> {
        let func = match self.globals.get(name) {
            Some(Value::Func(f)) => f.clone(),
            _ => return Err(format!("missing Lua function '{name}'")),
        };
        self.call_func(&func, args, 0)
    }

    fn exec_block(&mut self, stmts: &[Stmt], locals: &mut Vec<BTreeMap<String, Value>>) -> Result<Flow, String> {
        locals.push(BTreeMap::new());
        let mut flow = Flow::None;
        for s in stmts {
            flow = self.exec_stmt(s, locals)?;
            if !matches!(flow, Flow::None) {
                break;
            }
        }
        locals.pop();
        Ok(flow)
    }

    fn exec_stmt(&mut self, stmt: &Stmt, locals: &mut Vec<BTreeMap<String, Value>>) -> Result<Flow, String> {
        let line = stmt.line;
        match &stmt.kind {
            StmtKind::Break => Ok(Flow::Break),
            StmtKind::Return(exprs) => {
                let mut vals = Vec::with_capacity(exprs.len());
                for e in exprs {
                    vals.push(self.eval_expr(e, locals)?);
                }
                Ok(Flow::Return(vals))
            }
            StmtKind::Expr(e) => {
                self.eval_expr(e, locals)?;
                Ok(Flow::None)
            }
            StmtKind::LocalAssign { names, values } => {
                let mut evals = Vec::with_capacity(values.len());
                for v in values {
                    evals.push(self.eval_expr(v, locals)?);
                }
                if let Some(frame) = locals.last_mut() {
                    for (idx, name) in names.iter().enumerate() {
                        frame.insert(name.clone(), evals.get(idx).cloned().unwrap_or(Value::Nil));
                    }
                } else {
                    for (idx, name) in names.iter().enumerate() {
                        self.globals.insert(name.clone(), evals.get(idx).cloned().unwrap_or(Value::Nil));
                    }
                }
                Ok(Flow::None)
            }
            StmtKind::Assign { targets, values } => {
                let mut evals = Vec::with_capacity(values.len());
                for v in values {
                    evals.push(self.eval_expr(v, locals)?);
                }
                for (idx, t) in targets.iter().enumerate() {
                    let val = evals.get(idx).cloned().unwrap_or(Value::Nil);
                    self.assign_lval(t, val, locals)?;
                }
                Ok(Flow::None)
            }
            StmtKind::FuncDef { is_local, name, params, body } => {
                let func = Value::Func(Rc::new(FuncDef {
                    name: name.clone(),
                    params: params.clone(),
                    body: body.clone(),
                }));
                if *is_local {
                    if let Some(frame) = locals.last_mut() {
                        frame.insert(name.clone(), func);
                        return Ok(Flow::None);
                    }
                }
                self.globals.insert(name.clone(), func);
                Ok(Flow::None)
            }
            StmtKind::If { branches, else_body } => {
                for (cond, body) in branches {
                    if self.eval_expr(cond, locals)?.truthy() {
                        return self.exec_block(body, locals);
                    }
                }
                self.exec_block(else_body, locals)
            }
            StmtKind::While { cond, body } => {
                let mut guard = 0usize;
                while self.eval_expr(cond, locals)?.truthy() {
                    guard += 1;
                    if guard > 1_000_000 { return Err(format!("line {line}: while loop limit exceeded")); }
                    match self.exec_block(body, locals)? {
                        Flow::None => {}
                        Flow::Break => break,
                        Flow::Return(v) => return Ok(Flow::Return(v)),
                    }
                }
                Ok(Flow::None)
            }
            StmtKind::ForNum { var, start, stop, step, body } => {
                let mut cur = self.eval_expr(start, locals)?.as_f64(line)?;
                let limit = self.eval_expr(stop, locals)?.as_f64(line)?;
                let st = match step { Some(e) => self.eval_expr(e, locals)?.as_f64(line)?, None => 1.0 };
                if st == 0.0 { return Err(format!("line {line}: for loop step cannot be 0")); }
                let mut guard = 0usize;
                while (st > 0.0 && cur <= limit) || (st < 0.0 && cur >= limit) {
                    guard += 1;
                    if guard > 1_000_000 { return Err(format!("line {line}: for loop limit exceeded")); }
                    locals.push(BTreeMap::from([(var.clone(), Value::Num(cur))]));
                    let mut inner_flow = Flow::None;
                    for s in body {
                        inner_flow = self.exec_stmt(s, locals)?;
                        if !matches!(inner_flow, Flow::None) { break; }
                    }
                    locals.pop();
                    match inner_flow {
                        Flow::None => {}
                        Flow::Break => break,
                        Flow::Return(v) => return Ok(Flow::Return(v)),
                    }
                    cur += st;
                }
                Ok(Flow::None)
            }
        }
    }

    fn get_var(&self, name: &str, locals: &[BTreeMap<String, Value>]) -> Value {
        for frame in locals.iter().rev() {
            if let Some(v) = frame.get(name) {
                return v.clone();
            }
        }
        self.globals.get(name).cloned().unwrap_or(Value::Nil)
    }

    fn set_var(&mut self, name: &str, val: Value, locals: &mut [BTreeMap<String, Value>]) {
        for frame in locals.iter_mut().rev() {
            if frame.contains_key(name) {
                frame.insert(name.to_string(), val);
                return;
            }
        }
        self.globals.insert(name.to_string(), val);
    }

    fn assign_lval(&mut self, lval: &LValue, val: Value, locals: &mut Vec<BTreeMap<String, Value>>) -> Result<(), String> {
        match lval {
            LValue::Var(name) => {
                self.set_var(name, val, locals);
                Ok(())
            }
            LValue::Attr { obj, name } => {
                let line = obj.line;
                let o = self.eval_expr(obj, locals)?;
                if let Value::Table(t) = o {
                    t.borrow_mut().insert(TableKey::Str(name.clone()), val);
                    Ok(())
                } else {
                    Err(format!("line {line}: attempt to index non-table"))
                }
            }
            LValue::Index { obj, idx } => {
                let line = obj.line;
                let o = self.eval_expr(obj, locals)?;
                let i = self.eval_expr(idx, locals)?;
                if let Value::Table(t) = o {
                    let key = val_to_key(&i, line)?;
                    t.borrow_mut().insert(key, val);
                    Ok(())
                } else {
                    Err(format!("line {line}: attempt to index non-table"))
                }
            }
        }
    }

    fn eval_expr(&mut self, expr: &Expr, locals: &mut Vec<BTreeMap<String, Value>>) -> Result<Value, String> {
        let line = expr.line;
        match &expr.kind {
            ExprKind::Nil => Ok(Value::Nil),
            ExprKind::Bool(b) => Ok(Value::Bool(*b)),
            ExprKind::Num(v) => Ok(Value::Num(*v)),
            ExprKind::Str(s) => Ok(Value::Str(s.clone())),
            ExprKind::Var(name) => Ok(self.get_var(name, locals)),
            ExprKind::Table(fields) => {
                let mut map = BTreeMap::new();
                let mut next_idx = 1i64;
                for f in fields {
                    match f {
                        TableField::Array(e) => {
                            let v = self.eval_expr(e, locals)?;
                            map.insert(TableKey::Int(next_idx), v);
                            next_idx += 1;
                        }
                        TableField::Keyed(k, v) => {
                            let kv = self.eval_expr(k, locals)?;
                            let vv = self.eval_expr(v, locals)?;
                            map.insert(val_to_key(&kv, line)?, vv);
                        }
                    }
                }
                Ok(Value::Table(Rc::new(RefCell::new(map))))
            }
            ExprKind::Unary { op, rhs } => {
                let v = self.eval_expr(rhs, locals)?;
                match op {
                    UnOp::Not => Ok(Value::Bool(!v.truthy())),
                    UnOp::Neg => Ok(Value::Num(-v.as_f64(line)?)),
                    UnOp::Len => match v {
                        Value::Str(s) => Ok(Value::Num(s.len() as f64)),
                        Value::Table(t) => {
                            let b = t.borrow();
                            let mut n = 0i64;
                            while b.contains_key(&TableKey::Int(n + 1)) {
                                n += 1;
                            }
                            Ok(Value::Num(n as f64))
                        }
                        _ => Err(format!("line {line}: attempt to get length of non-table/string")),
                    },
                }
            }
            ExprKind::Binary { op: BinOp::And, lhs, rhs } => {
                let l = self.eval_expr(lhs, locals)?;
                if !l.truthy() { Ok(l) } else { self.eval_expr(rhs, locals) }
            }
            ExprKind::Binary { op: BinOp::Or, lhs, rhs } => {
                let l = self.eval_expr(lhs, locals)?;
                if l.truthy() { Ok(l) } else { self.eval_expr(rhs, locals) }
            }
            ExprKind::Binary { op, lhs, rhs } => {
                let l = self.eval_expr(lhs, locals)?;
                let r = self.eval_expr(rhs, locals)?;
                match op {
                    BinOp::Eq => Ok(Value::Bool(l.eq_val(&r))),
                    BinOp::Ne => Ok(Value::Bool(!l.eq_val(&r))),
                    BinOp::Concat => Ok(Value::Str(format!("{}{}", l.as_str(line)?, r.as_str(line)?))),
                    BinOp::Add => Ok(Value::Num(l.as_f64(line)? + r.as_f64(line)?)),
                    BinOp::Sub => Ok(Value::Num(l.as_f64(line)? - r.as_f64(line)?)),
                    BinOp::Mul => Ok(Value::Num(l.as_f64(line)? * r.as_f64(line)?)),
                    BinOp::Div => Ok(Value::Num(l.as_f64(line)? / r.as_f64(line)?)),
                    BinOp::FloorDiv => Ok(Value::Num((l.as_f64(line)? / r.as_f64(line)?).floor())),
                    BinOp::Mod => Ok(Value::Num(l.as_f64(line)? % r.as_f64(line)?)),
                    BinOp::Pow => Ok(Value::Num(l.as_f64(line)?.powf(r.as_f64(line)?))),
                    BinOp::Lt | BinOp::Le | BinOp::Gt | BinOp::Ge => {
                        let ok = match (&l, &r) {
                            (Value::Str(a), Value::Str(b)) => match op {
                                BinOp::Lt => a < b,
                                BinOp::Le => a <= b,
                                BinOp::Gt => a > b,
                                BinOp::Ge => a >= b,
                                _ => unreachable!(),
                            },
                            _ => {
                                let a = l.as_f64(line)?;
                                let b = r.as_f64(line)?;
                                match op {
                                    BinOp::Lt => a < b,
                                    BinOp::Le => a <= b,
                                    BinOp::Gt => a > b,
                                    BinOp::Ge => a >= b,
                                    _ => unreachable!(),
                                }
                            }
                        };
                        Ok(Value::Bool(ok))
                    }
                    BinOp::And | BinOp::Or => unreachable!(),
                }
            }
            ExprKind::Attr { obj, name } => {
                let o = self.eval_expr(obj, locals)?;
                match o {
                    Value::Table(t) => Ok(t.borrow().get(&TableKey::Str(name.clone())).cloned().unwrap_or(Value::Nil)),
                    _ => Err(format!("line {line}: attempt to index non-table")),
                }
            }
            ExprKind::Index { obj, idx } => {
                let o = self.eval_expr(obj, locals)?;
                let i = self.eval_expr(idx, locals)?;
                match o {
                    Value::Table(t) => Ok(t.borrow().get(&val_to_key(&i, line)?).cloned().unwrap_or(Value::Nil)),
                    _ => Err(format!("line {line}: attempt to index non-table")),
                }
            }
            ExprKind::Call { callee, args } => {
                let c = self.eval_expr(callee, locals)?;
                let mut eval_args = Vec::with_capacity(args.len());
                for a in args {
                    eval_args.push(self.eval_expr(a, locals)?);
                }
                match c {
                    Value::Func(f) => self.call_func(&f, eval_args, line),
                    Value::Native(name) => call_native(name, eval_args, line),
                    _ => Err(format!("line {line}: attempt to call non-function")),
                }
            }
        }
    }

    fn call_func(&mut self, func: &FuncDef, args: Vec<Value>, _line: usize) -> Result<Value, String> {
        let mut frame = BTreeMap::new();
        for (idx, pname) in func.params.iter().enumerate() {
            frame.insert(pname.clone(), args.get(idx).cloned().unwrap_or(Value::Nil));
        }
        let mut locals = vec![frame];
        let mut flow = Flow::None;
        for s in &func.body {
            flow = self.exec_stmt(s, &mut locals)?;
            if !matches!(flow, Flow::None) { break; }
        }
        match flow {
            Flow::None | Flow::Break => Ok(Value::Nil),
            Flow::Return(vs) => Ok(vs.into_iter().next().unwrap_or(Value::Nil)),
        }
    }
}

fn val_to_key(v: &Value, line: usize) -> Result<TableKey, String> {
    match v {
        Value::Num(x) => Ok(TableKey::Int(*x as i64)),
        Value::Str(s) => Ok(TableKey::Str(s.clone())),
        _ => Err(format!("line {line}: unsupported table key")),
    }
}

fn call_native(name: &str, args: Vec<Value>, line: usize) -> Result<Value, String> {
    match name {
        "tonumber" => match args.first() {
            Some(Value::Num(v)) => Ok(Value::Num(*v)),
            Some(Value::Str(s)) => Ok(s.trim().parse::<f64>().map(Value::Num).unwrap_or(Value::Nil)),
            _ => Ok(Value::Nil),
        },
        "tostring" => Ok(Value::Str(args.first().map(|v| v.display()).unwrap_or_else(|| "nil".to_string()))),
        "type" => {
            let t = match args.first() {
                None | Some(Value::Nil) => "nil",
                Some(Value::Bool(_)) => "boolean",
                Some(Value::Num(_)) => "number",
                Some(Value::Str(_)) => "string",
                Some(Value::Table(_)) => "table",
                Some(Value::Func(_) | Value::Native(_)) => "function",
            };
            Ok(Value::Str(t.to_string()))
        }
        "math.abs" => Ok(Value::Num(args.first().ok_or("missing arg")?.as_f64(line)?.abs())),
        "math.floor" => Ok(Value::Num(args.first().ok_or("missing arg")?.as_f64(line)?.floor())),
        "math.ceil" => Ok(Value::Num(args.first().ok_or("missing arg")?.as_f64(line)?.ceil())),
        "math.min" | "math.max" => {
            if args.is_empty() { return Err(format!("line {line}: {name} needs >= 1 arg")); }
            let mut best = args[0].as_f64(line)?;
            for a in args.iter().skip(1) {
                let v = a.as_f64(line)?;
                best = if name == "math.min" { best.min(v) } else { best.max(v) };
            }
            Ok(Value::Num(best))
        }
        "table.insert" => {
            if let Some(Value::Table(t)) = args.first() {
                let val = args.get(1).cloned().unwrap_or(Value::Nil);
                let mut b = t.borrow_mut();
                let mut n = 0i64;
                while b.contains_key(&TableKey::Int(n + 1)) { n += 1; }
                b.insert(TableKey::Int(n + 1), val);
                Ok(Value::Nil)
            } else { Err(format!("line {line}: table.insert expects table")) }
        }
        "table.remove" => {
            if let Some(Value::Table(t)) = args.first() {
                let mut b = t.borrow_mut();
                let mut n = 0i64;
                while b.contains_key(&TableKey::Int(n + 1)) { n += 1; }
                let idx = args.get(1).map(|v| v.as_i64(line)).transpose()?.unwrap_or(n);
                let removed = b.remove(&TableKey::Int(idx)).unwrap_or(Value::Nil);
                for k in idx..n {
                    if let Some(next_v) = b.remove(&TableKey::Int(k + 1)) {
                        b.insert(TableKey::Int(k), next_v);
                    }
                }
                Ok(removed)
            } else { Err(format!("line {line}: table.remove expects table")) }
        }

        "instrument_count" => Ok(Value::Num(unsafe { abi::tf_instrument_count() } as f64)),
        "target_instrument" => Ok(Value::Num(unsafe { abi::tf_target_instrument() } as f64)),
        "find_instrument" => {
            let sym = args.first().ok_or("missing symbol")?.as_str(line)?;
            let b = sym.as_bytes();
            Ok(Value::Num(unsafe { abi::tf_find_instrument(b.as_ptr() as i32, b.len() as i32) } as f64))
        }
        "instrument_price_scale" => Ok(Value::Num(unsafe { abi::tf_instrument_price_scale(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) } as f64)),
        "instrument_qty_scale" => Ok(Value::Num(unsafe { abi::tf_instrument_qty_scale(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) } as f64)),
        "instrument_quote_scale" => Ok(Value::Num(unsafe { abi::tf_instrument_quote_scale(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) } as f64)),
        "instrument_price_tick_atoms" => Ok(Value::Num(unsafe { abi::tf_instrument_price_tick_atoms(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) } as f64)),
        "instrument_qty_step_atoms" => Ok(Value::Num(unsafe { abi::tf_instrument_qty_step_atoms(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) } as f64)),
        "fee_ppm" => Ok(Value::Num(unsafe { abi::tf_fee_ppm() } as f64)),
        "maker_fee_ppm" => Ok(Value::Num(unsafe { abi::tf_maker_fee_ppm() } as f64)),

        "param" | "param_str" | "param_raw" => {
            let key = args.first().ok_or("missing key")?.as_str(line)?;
            let kb = key.as_bytes();
            let len = unsafe { abi::tf_param_raw(kb.as_ptr() as i32, kb.len() as i32, 0, 0) };
            if len < 0 {
                return args.get(1).cloned().ok_or_else(|| format!("line {line}: required parameter '{key}' missing"));
            }
            let mut buf = vec![0u8; len as usize];
            unsafe { abi::tf_param_raw(kb.as_ptr() as i32, kb.len() as i32, buf.as_mut_ptr() as i32, len) };
            Ok(Value::Str(String::from_utf8(buf).map_err(|_| "invalid utf8")?))
        }
        "param_int" | "param_i64" => {
            let key = args.first().ok_or("missing key")?.as_str(line)?;
            let kb = key.as_bytes();
            if args.len() < 2 && unsafe { abi::tf_param_raw(kb.as_ptr() as i32, kb.len() as i32, 0, 0) } < 0 {
                return Err(format!("line {line}: required parameter '{key}' missing"));
            }
            let def = args.get(1).map(|v| v.as_i64(line)).transpose()?.unwrap_or(0);
            Ok(Value::Num(unsafe { abi::tf_param_i64(kb.as_ptr() as i32, kb.len() as i32, def) } as f64))
        }
        "param_float" | "param_f64" => {
            let key = args.first().ok_or("missing key")?.as_str(line)?;
            let kb = key.as_bytes();
            if args.len() < 2 && unsafe { abi::tf_param_raw(kb.as_ptr() as i32, kb.len() as i32, 0, 0) } < 0 {
                return Err(format!("line {line}: required parameter '{key}' missing"));
            }
            let def = args.get(1).map(|v| v.as_f64(line)).transpose()?.unwrap_or(0.0);
            Ok(Value::Num(unsafe { abi::tf_param_f64(kb.as_ptr() as i32, kb.len() as i32, def) }))
        }
        "param_duration_ns" => {
            let key = args.first().ok_or("missing key")?.as_str(line)?;
            let kb = key.as_bytes();
            if args.len() < 2 && unsafe { abi::tf_param_raw(kb.as_ptr() as i32, kb.len() as i32, 0, 0) } < 0 {
                return Err(format!("line {line}: required parameter '{key}' missing"));
            }
            let def = args.get(1).map(|v| v.as_i64(line)).transpose()?.unwrap_or(0);
            Ok(Value::Num(unsafe { abi::tf_param_duration_ns(kb.as_ptr() as i32, kb.len() as i32, def) } as f64))
        }
        "param_ppm" => {
            let key = args.first().ok_or("missing key")?.as_str(line)?;
            let kb = key.as_bytes();
            if args.len() < 2 && unsafe { abi::tf_param_raw(kb.as_ptr() as i32, kb.len() as i32, 0, 0) } < 0 {
                return Err(format!("line {line}: required parameter '{key}' missing"));
            }
            let def = args.get(1).map(|v| v.as_i64(line)).transpose()?.unwrap_or(0);
            Ok(Value::Num(unsafe { abi::tf_param_ppm(kb.as_ptr() as i32, kb.len() as i32, def) } as f64))
        }

        "now_ns" => Ok(Value::Num(unsafe { abi::tf_now_ns() } as f64)),
        "ordinal" => Ok(Value::Num(unsafe { abi::tf_ordinal() } as f64)),
        "book_available" => Ok(Value::Bool(unsafe { abi::tf_book_available(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) } != 0)),
        "best_bid" => Ok(Value::Num(unsafe { abi::tf_best_bid_f64(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) })),
        "best_ask" => Ok(Value::Num(unsafe { abi::tf_best_ask_f64(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) })),
        "best_bid_qty" => Ok(Value::Num(unsafe { abi::tf_best_bid_qty_f64(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) })),
        "best_ask_qty" => Ok(Value::Num(unsafe { abi::tf_best_ask_qty_f64(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) })),
        "best_bid_atoms" => Ok(Value::Num(unsafe { abi::tf_best_bid_atoms(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) } as f64)),
        "best_ask_atoms" => Ok(Value::Num(unsafe { abi::tf_best_ask_atoms(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) } as f64)),
        "best_bid_qty_atoms" => Ok(Value::Num(unsafe { abi::tf_best_bid_qty_atoms(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) } as f64)),
        "best_ask_qty_atoms" => Ok(Value::Num(unsafe { abi::tf_best_ask_qty_atoms(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) } as f64)),

        "buys_allowed" => Ok(Value::Bool(unsafe { abi::tf_buys_allowed() } != 0)),
        "sells_allowed" => Ok(Value::Bool(unsafe { abi::tf_sells_allowed() } != 0)),
        "available" => {
            let a = args.first().ok_or("missing asset")?.as_str(line)?;
            let b = a.as_bytes();
            Ok(Value::Num(unsafe { abi::tf_asset_available_f64(b.as_ptr() as i32, b.len() as i32) }))
        }
        "available_atoms" => {
            let a = args.first().ok_or("missing asset")?.as_str(line)?;
            let b = a.as_bytes();
            Ok(Value::Num(unsafe { abi::tf_asset_available_atoms(b.as_ptr() as i32, b.len() as i32) } as f64))
        }
        "cost_basis" => {
            let a = args.first().ok_or("missing asset")?.as_str(line)?;
            let b = a.as_bytes();
            Ok(Value::Num(unsafe { abi::tf_asset_cost_basis_f64(b.as_ptr() as i32, b.len() as i32) }))
        }
        "open_order_count" => Ok(Value::Num(unsafe { abi::tf_open_order_count() } as f64)),
        "open_order_id" => Ok(Value::Num(unsafe { abi::tf_open_order_id(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) } as f64)),
        "open_order_side" => Ok(Value::Num(unsafe { abi::tf_open_order_side(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) } as f64)),
        "open_order_instrument" => Ok(Value::Num(unsafe { abi::tf_open_order_instrument(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) } as f64)),
        "open_order_price" => Ok(Value::Num(unsafe { abi::tf_open_order_price_f64(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) })),
        "open_order_qty" => Ok(Value::Num(unsafe { abi::tf_open_order_qty_f64(args.first().map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32) })),

        "place_market" => {
            if args.len() < 4 { return Err(format!("line {line}: place_market(inst, side, qty, max_spend, signal)")); }
            let sig = args.get(4).map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32;
            Ok(Value::Num(unsafe { abi::tf_place_market_f64(args[0].as_i64(line)? as i32, args[1].as_i64(line)? as i32, args[2].as_f64(line)?, args[3].as_f64(line)?, sig) } as f64))
        }
        "place_market_atoms" => {
            if args.len() < 4 { return Err(format!("line {line}: place_market_atoms(...)")); }
            let sig = args.get(4).map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32;
            Ok(Value::Num(unsafe { abi::tf_place_market_atoms(args[0].as_i64(line)? as i32, args[1].as_i64(line)? as i32, args[2].as_i64(line)?, args[3].as_i64(line)?, sig) } as f64))
        }
        "place_limit" => {
            if args.len() < 4 { return Err(format!("line {line}: place_limit(...)")); }
            let po = args.get(4).map(|v| v.truthy()).unwrap_or(true);
            let sig = args.get(5).map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32;
            Ok(Value::Num(unsafe { abi::tf_place_limit_f64(args[0].as_i64(line)? as i32, args[1].as_i64(line)? as i32, args[2].as_f64(line)?, args[3].as_f64(line)?, if po { 1 } else { 0 }, sig) } as f64))
        }
        "place_limit_atoms" => {
            if args.len() < 4 { return Err(format!("line {line}: place_limit_atoms(...)")); }
            let po = args.get(4).map(|v| v.truthy()).unwrap_or(true);
            let sig = args.get(5).map(|v| v.as_i64(line)).transpose()?.unwrap_or(0) as i32;
            Ok(Value::Num(unsafe { abi::tf_place_limit_atoms(args[0].as_i64(line)? as i32, args[1].as_i64(line)? as i32, args[2].as_i64(line)?, args[3].as_i64(line)?, if po { 1 } else { 0 }, sig) } as f64))
        }
        "buy_market" => {
            if args.len() < 3 { return Err(format!("line {line}: buy_market(inst, qty, max_spend, signal)")); }
            let sig = args.get(3).map(|v| v.as_i64(line)).transpose()?.unwrap_or(1) as i32;
            Ok(Value::Num(unsafe { abi::tf_place_market_f64(args[0].as_i64(line)? as i32, 0, args[1].as_f64(line)?, args[2].as_f64(line)?, sig) } as f64))
        }
        "sell_market" => {
            if args.len() < 2 { return Err(format!("line {line}: sell_market(inst, qty, signal)")); }
            let sig = args.get(2).map(|v| v.as_i64(line)).transpose()?.unwrap_or(2) as i32;
            Ok(Value::Num(unsafe { abi::tf_place_market_f64(args[0].as_i64(line)? as i32, 1, args[1].as_f64(line)?, 0.0, sig) } as f64))
        }
        "buy_limit" => {
            if args.len() < 3 { return Err(format!("line {line}: buy_limit(inst, qty, price, post_only, signal)")); }
            let po = args.get(3).map(|v| v.truthy()).unwrap_or(true);
            let sig = args.get(4).map(|v| v.as_i64(line)).transpose()?.unwrap_or(1) as i32;
            Ok(Value::Num(unsafe { abi::tf_place_limit_f64(args[0].as_i64(line)? as i32, 0, args[1].as_f64(line)?, args[2].as_f64(line)?, if po { 1 } else { 0 }, sig) } as f64))
        }
        "sell_limit" => {
            if args.len() < 3 { return Err(format!("line {line}: sell_limit(inst, qty, price, post_only, signal)")); }
            let po = args.get(3).map(|v| v.truthy()).unwrap_or(true);
            let sig = args.get(4).map(|v| v.as_i64(line)).transpose()?.unwrap_or(2) as i32;
            Ok(Value::Num(unsafe { abi::tf_place_limit_f64(args[0].as_i64(line)? as i32, 1, args[1].as_f64(line)?, args[2].as_f64(line)?, if po { 1 } else { 0 }, sig) } as f64))
        }
        "cancel" => Ok(Value::Bool(unsafe { abi::tf_cancel_order(args.first().ok_or("missing id")?.as_i64(line)?) } != 0)),
        "notice" => {
            let msg = args.first().ok_or("missing text")?.display();
            let b = msg.as_bytes();
            Ok(Value::Num(unsafe { abi::tf_notice(b.as_ptr() as i32, b.len() as i32) } as f64))
        }
        "set_status" => {
            let msg = args.first().ok_or("missing text")?.display();
            let b = msg.as_bytes();
            Ok(Value::Num(unsafe { abi::tf_set_status(b.as_ptr() as i32, b.len() as i32) } as f64))
        }
        "fail" => {
            let msg = args.first().map(|v| v.display()).unwrap_or_else(|| "strategy failed".to_string());
            Err(format!("line {line}: {msg}"))
        }
        _ => Err(format!("line {line}: unknown function '{name}'")),
    }
}
