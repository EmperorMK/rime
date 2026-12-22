const std = @import("std");

fn printInt(io: std.Io, v: i64) void {
    var buf: [64]u8 = undefined;
    const out = std.fmt.bufPrint(&buf, "{d}\n", .{v}) catch return;
    std.Io.File.stdout().writeStreamingAll(io, out) catch return;
}

fn fib(n: i64) i64 {
    if (n < 2) return n;
    return fib(n - 1) + fib(n - 2);
}

pub fn main(init: std.process.Init) void {
    printInt(init.io, fib(32));
}
