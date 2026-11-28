mod abi;
mod eval;
mod lexer;
mod parser;

use eval::{Value, Vm};
use std::cell::RefCell;

thread_local! {
    static VM: RefCell<Option<Vm>> = const { RefCell::new(None) };
}

fn read_script_source() -> Result<String, String> {
    let len = unsafe { abi::tf_script_len() };
    if len <= 0 {
        return Err("empty script source".to_string());
    }
    let mut buf = vec![0u8; len as usize];
    let got = unsafe { abi::tf_read_script(buf.as_mut_ptr() as i32, len) };
    if got < 0 {
        return Err("failed to read script bytes from host".to_string());
    }
    String::from_utf8(buf).map_err(|_| "script source is not valid UTF-8".to_string())
}

fn check_guest_rc(val: Value, fn_name: &str) -> Result<(), String> {
    if let Value::Int(rc) = val {
        if rc != 0 {
            return Err(format!("Go function '{fn_name}' returned error code {rc}"));
        }
    }
    Ok(())
}

#[no_mangle]
pub extern "C" fn tf_init() -> i32 {
    let res = (|| -> Result<(), String> {
        let src = read_script_source()?;
        let tokens = lexer::tokenize(&src)?;
        let prog = parser::parse_program(&tokens)?;
        let mut vm = Vm::new();
        vm.load_program(&prog)?;

        if vm.has_func("tf_init") {
            let rv = vm.call_named("tf_init", Vec::new())?;
            check_guest_rc(rv, "tf_init")?;
        } else if vm.has_func("Init") {
            let rv = vm.call_named("Init", Vec::new())?;
            check_guest_rc(rv, "Init")?;
        }

        if !vm.has_func("tf_on_market") && !vm.has_func("OnMarket") {
            return Err("Go strategy must define 'func tf_on_market(inst int32) int32' or 'func OnMarket(inst int32)'".to_string());
        }

        VM.with(|cell| {
            *cell.borrow_mut() = Some(vm);
        });
        Ok(())
    })();

    match res {
        Ok(()) => 0,
        Err(msg) => {
            abi::fail(&msg);
            -1
        }
    }
}

#[no_mangle]
pub extern "C" fn tf_on_market(event_instrument: i32) -> i32 {
    let res = VM.with(|cell| -> Result<(), String> {
        let mut borrow = cell.borrow_mut();
        let vm = borrow.as_mut().ok_or_else(|| "Go runtime not initialized".to_string())?;
        let args = vec![Value::Int(event_instrument as i64)];
        if vm.has_func("tf_on_market") {
            let rv = vm.call_named("tf_on_market", args)?;
            check_guest_rc(rv, "tf_on_market")?;
        } else {
            let rv = vm.call_named("OnMarket", args)?;
            check_guest_rc(rv, "OnMarket")?;
        }
        Ok(())
    });

    match res {
        Ok(()) => 0,
        Err(msg) => {
            abi::fail(&msg);
            -1
        }
    }
}

#[no_mangle]
pub extern "C" fn tf_set_next_order_id(next_id: i64) {
    let _ = VM.with(|cell| -> Result<(), String> {
        let mut borrow = cell.borrow_mut();
        let Some(vm) = borrow.as_mut() else {
            return Ok(());
        };
        if vm.has_func("tf_set_next_order_id") {
            vm.call_named("tf_set_next_order_id", vec![Value::Int(next_id)])?;
        } else if vm.has_func("SetNextOrderID") {
            vm.call_named("SetNextOrderID", vec![Value::Int(next_id)])?;
        }
        Ok(())
    });
}
