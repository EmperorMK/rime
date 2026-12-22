const std = @import("std");

fn printInt(io: std.Io, v: i64) void {
    var buf: [64]u8 = undefined;
    const out = std.fmt.bufPrint(&buf, "{d}\n", .{v}) catch return;
    std.Io.File.stdout().writeStreamingAll(io, out) catch return;
}

fn isPrime(n: i64) bool {
    if (n < 2) return false;
    var d: i64 = 2;
    while (d * d <= n) : (d += 1) {
        if (@rem(n, d) == 0) return false;
    }
    return true;
}

pub fn main(init: std.process.Init) void {
    var count: i64 = 0;
    var i: i64 = 2;
    while (i < 100000) : (i += 1) {
        if (isPrime(i)) count += 1;
    }
    printInt(init.io, count);
}
