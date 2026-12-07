#!/usr/bin/env node

import fs from 'node:fs';
import path from 'node:path';
import tty from 'node:tty';

const EAGAIN = 6;
const POLLIN = 1;
const POLLOUT = 4;

const [moduleFile, ...qemuArgs] = process.argv.slice(2);
if (!moduleFile || !moduleFile.match(/\.m?js$/)) {
	console.error('Usage: qemu_wasm.mjs QEMU_JS [QEMU_ARG...]');
	process.exit(1);
}

const modulePath = path.resolve(moduleFile);
const qemu = await import(modulePath);

const Module = {
	arguments: qemuArgs,
	mainScriptUrlOrBlob: modulePath,
	preRun: [
		(module) => Object.assign(module.ENV, process.env),
		(module) => openStreamsWithPoll(module.FS),
	],
};

process.on('SIGINT', () => process.exit(130));
process.on('SIGTERM', () => process.exit(143));

await qemu.default(Module);

/*
 * NODERAWFS reads a host file with a blocking fs.readSync() and reports every
 * file ready in poll(), so a FIFO or a terminal (a serial port of the guest)
 * would stall the main loop in read().  Open those as streams that receive
 * the data asynchronously and report it to poll() when it is there.
 */
function openStreamsWithPoll(FS) {
	const open = FS.open;

	FS.open = (file, flags, mode) => {
		const fd = typeof file === 'string' ? openPolledFile(file) : null;
		if (fd === null) {
			return open(file, flags, mode);
		}
		return createPolledStream(FS, file, fd, flags);
	};
}

function openPolledFile(file) {
	let fd;

	try {
		const stats = fs.statSync(file);
		if (!stats.isFIFO() && !stats.isCharacterDevice()) {
			return null;
		}
		fd = fs.openSync(file, 'r+');
	} catch {
		return null;
	}
	if (fs.fstatSync(fd).isFIFO() || tty.isatty(fd)) {
		return fd;
	}
	fs.closeSync(fd);
	return null;
}

function createPolledStream(FS, file, fd, flags) {
	const node = new FS.FSNode(null, path.basename(file), 0o20666, 0);
	const received = [];
	let ended = false;
	const reader = fs.createReadStream(null, { fd, autoClose: false });

	reader.on('data', (chunk) => {
		received.push(chunk);
		node.notifyListeners(POLLIN);
	});
	reader.on('end', () => {
		ended = true;
		node.notifyListeners(POLLIN);
	});

	node.stream_ops = {
		read(_stream, buffer, offset, length) {
			if (!received.length) {
				if (ended) {
					return 0;
				}
				throw new FS.ErrnoError(EAGAIN);
			}
			let count = 0;
			while (received.length && count < length) {
				const chunk = received[0];
				const n = Math.min(chunk.length, length - count);
				buffer.set(chunk.subarray(0, n), offset + count);
				count += n;
				if (n === chunk.length) {
					received.shift();
				} else {
					received[0] = chunk.subarray(n);
				}
			}
			return count;
		},
		write(_stream, buffer, offset, length) {
			return fs.writeSync(fd, buffer, offset, length);
		},
		poll() {
			return (received.length || ended ? POLLIN : 0) | POLLOUT;
		},
		close() {
			reader.destroy();
			fs.closeSync(fd);
		},
	};
	return FS.createStream({ node, stream_ops: node.stream_ops, flags, path: file, position: 0, seekable: false });
}
