const std = @import("std");

fn printInt(io: std.Io, v: i64) void {
    var buf: [64]u8 = undefined;
    const out = std.fmt.bufPrint(&buf, "{d}\n", .{v}) catch return;
    std.Io.File.stdout().writeStreamingAll(io, out) catch return;
}

fn steps(n: i64) i64 {
    var x = n;
    var s: i64 = 0;
    while (x != 1) {
        if (@rem(x, 2) == 0) {
            x = @divTrunc(x, 2);
        } else {
            x = 3 * x + 1;
        }
        s += 1;
    }
    return s;
}

pub fn main(init: std.process.Init) void {
    var best: i64 = 0;
    var best_n: i64 = 0;
    var i: i64 = 1;
    while (i < 1000000) : (i += 1) {
        const s = steps(i);
        if (s > best) {
            best = s;
            best_n = i;
        }
    }
    printInt(init.io, best_n);
    printInt(init.io, best);
}
