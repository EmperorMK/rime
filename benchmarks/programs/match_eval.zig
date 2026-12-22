const std = @import("std");

fn printInt(io: std.Io, v: i64) void {
    var buf: [64]u8 = undefined;
    const out = std.fmt.bufPrint(&buf, "{d}\n", .{v}) catch return;
    std.Io.File.stdout().writeStreamingAll(io, out) catch return;
}

const Op = union(enum) {
    lit: i64,
    add,
    mul,
};

fn apply(op: Op, acc: i64) i64 {
    return switch (op) {
        .lit => |v| v,
        .add => acc + 3,
        .mul => acc * 2,
    };
}

pub fn main(init: std.process.Init) void {
    var acc: i64 = 0;
    var i: i64 = 0;
    while (i < 500000) : (i += 1) {
        acc = apply(.{ .lit = i }, acc);
        acc = apply(.add, acc);
        acc = apply(.mul, acc);
    }
    printInt(init.io, acc);
}
