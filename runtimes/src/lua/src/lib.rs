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

#[no_mangle]
pub extern "C" fn tf_init() -> i32 {
    let res = (|| -> Result<(), String> {
        let src = read_script_source()?;
        let tokens = lexer::tokenize(&src)?;
        let stmts = parser::parse_chunk(&tokens)?;
        let mut vm = Vm::new();
        vm.exec_chunk(&stmts)?;
        if vm.has_func("init") {
            vm.call_named("init", Vec::new())?;
        }
        if !vm.has_func("on_market") {
            return Err("Lua strategy must define 'function on_market(inst) ... end'".to_string());
        }
        VM.with(|cell| *cell.borrow_mut() = Some(vm));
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
        let vm = borrow.as_mut().ok_or_else(|| "Lua runtime not initialized".to_string())?;
        vm.call_named("on_market", vec![Value::Num(event_instrument as f64)])?;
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
