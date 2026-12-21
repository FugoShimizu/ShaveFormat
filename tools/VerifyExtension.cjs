// 実際のフォーマッターを起動し，拡張機能の受信・取消・要求の差替を検査する
// 読込後に検査全体で共有する拡張機能の操作と上限
let ForDisplay;
let MaxInputBytes;
let RunFormatter; // 実行する拡張機能の操作
const ChildProcess = require("node:child_process");
const { EventEmitter } = require("node:events");
const FileSystem = require("node:fs");
const ModuleApi = require("node:module");
const Os = require("node:os");
const Path = require("node:path");
const Vm = require("node:vm");
const Assert = require("node:assert/strict");

/**
 * 生成物を作らず，型を除いたソースを同じモジュール文脈で実行する
 * モジュールの本文長 N に対して O(N)
 * @param Context 実行文脈
 * @param Filename 対象ソース
 * @param Dependencies 登録境界の代替操作
 * @return リンク済のモジュール
 */
async function SourceModule(Context, Filename, Dependencies) {
	// 型を消去したソースと実行文脈の準備
	const Source = ModuleApi.stripTypeScriptTypes(FileSystem.readFileSync(Filename, "utf8"));
	const Loaded = new Vm.SourceTextModule(Source, { context: Context, identifier: Filename });
	await Loaded.link(
		async Name => {
			// 相対参照と模擬依存の選択
			if(Name.startsWith(".") && !Dependencies) {
				// 相対参照のソースの返戻
				return SourceModule(Context, Path.resolve(Path.dirname(Filename), Name + ".ts"), null);
			}
			const Dependency = Dependencies ? Dependencies[Name] : require(Name), Names = Object.keys(Dependency);
			// 呼出時に子プロセスの模擬操作への差替を参照するモジュールの返戻
			return new Vm.SyntheticModule(
				Names,
				function() {
					// 公開する名前と値の登録
					for(const Key of Names) {
						this.setExport(
							Key,
							!Dependencies && typeof Dependency[Key] === "function" ? (...Args) => Dependency[Key](...Args) : Dependency[Key]
						);
					}
					// 終了
					return;
				},
				{ context: Context }
			);
		}
	);
	// リンクしたモジュールの返戻
	return Loaded;
}

/**
 * 生成済の拡張機能，又は型消去だけで実行するソースを読み込む
 * @param Filename 生成済のモジュールの位置
 * @param Dependencies 登録境界の代替操作
 * @return 公開する操作
 */
async function LoadTestModule(Filename, Dependencies = null) {
	// 生成済の実モジュール又は独立文脈の選択
	if(!process.argv.includes("--source")) {
		// 生成済の実モジュールの返戻
		if(!Dependencies) return require(Filename);
		const Exported = {};
		Vm.runInNewContext(
			FileSystem.readFileSync(Filename, "utf8"),
			{
				exports: Exported,
				require: Name => Dependencies[Name],
				process: Dependencies.process ?? process,
				Buffer,
				setTimeout,
				clearTimeout
			},
			{ filename: Filename }
		);
		// 模擬文脈で公開した操作の返戻
		return Exported;
	}
	const Context = Vm.createContext(
		{
			process: Dependencies?.process ?? process,
			Buffer,
			setTimeout: (...Args) => setTimeout(...Args),
			clearTimeout: (...Args) => clearTimeout(...Args),
			queueMicrotask
		}
	);
	const Loaded = await SourceModule(Context, Filename.replace(/[/\\]out[/\\]/, "/src/").replace(/\.js$/, ".ts"), Dependencies);
	await Loaded.evaluate();
	// 実行済の公開操作の返戻
	return Loaded.namespace;
}

/**
 * 取消の発行元を作る
 * @return 購読と解除を扱う合図及び発行関数
 */
function Cancellation() {
	// 取消の購読者の集合
	const Callbacks = new Set;
	let IsCancelled = false;
	// 子の処理へ渡す合図と，テストから取消を発行する関数の返戻
	return {
		Token: {
			/**
			 * 現在の取消状態を取得する
			 * @return 取消済なら真
			 */
			get isCancellationRequested() {
				// 現在の取消状態の返戻
				return IsCancelled;
			},
			/**
			 * 取消の受取を登録する
			 * @param Callback 取消時に呼び出す関数
			 * @return 購読の解除手段
			 */
			onCancellationRequested(Callback) {
				// 取消時に呼び出す購読の登録
				Callbacks.add(Callback);
				// 取消の購読解除手段の返戻
				return { dispose: () => Callbacks.delete(Callback) };
			}
		},
		// 登録した購読へ取消を通知する発行操作
		Cancel: () => {
			// 状態の確定後の取消通知
			IsCancelled = true;
			Callbacks.forEach(Callback => Callback());
			// 終了
			return;
		}
	};
}

/**
 * 起動失敗の購読・コードの保持と，終了後の枠・予約量の返却を検査する
 * @param Channel 記録先
 * @return 検査の完了
 * @throws AssertionError 起動失敗又は後続要求の受理が契約と異なる場合
 */
async function VerifySpawnFailures(Channel) {
	// 標準入出力の欠落・同期例外・待機からの起動の組合せ
	const OriginalSpawn = ChildProcess.spawn, Src = Buffer.from("int x;\n"), Large = Buffer.alloc(MaxInputBytes - 512);
	try {
		for(
			const [ErrorCode, HasStreams, IsThrown, IsQueued] of [
				["EAGAIN", true, false, false],
				["EMFILE", false, false, false],
				["EMFILE", false, false, true],
				["ENFILE", false, false, false],
				["ENOENT", true, false, false],
				["ENOMEM", true, true, false],
				[undefined, false, false, false]
			]
		) {
			const Children = [];
			let IsFailing = !IsQueued;
			ChildProcess.spawn = () => {
				// 同期起動例外の発行
				if(IsFailing && IsThrown) throw Object.assign(new Error("mock spawn failure"), { code: ErrorCode });
				// 起動した子と，標準入出力の準備
				const Child = new EventEmitter;
				if(!IsFailing || HasStreams) {
					Child.stdin = new EventEmitter;
					Child.stdin.end = () => {};
					Child.stdout = new EventEmitter;
					Child.stderr = new EventEmitter;
				}
				Children.push(Child);
				// 模擬子プロセスの返戻
				return Child;
			};
			// 実行中の正常な要求が有る場合の待機からの起動
			const Blocker = IsQueued ? RunFormatter("mock", Src, "spawn-blocker", "c", 128, Cancellation().Token, Channel) : undefined;
			IsFailing = true;
			const Failed = RunFormatter("mock", Src, "spawn-failure", "c", 128, Cancellation().Token, Channel);
			void Failed.catch(() => {});
			if(Blocker) {
				Children[0].emit("close", 0, null);
				Assert.equal((await Blocker).Kind, "completed");
			}
			// ストリームの有無に依らない終了購読と，起動失敗の発行
			if(!IsThrown) {
				const Child = Children.at(-1);
				Assert.equal(Child.listenerCount("error"), 1);
				Assert.equal(Child.listenerCount("close"), 1);
				if(ErrorCode) Child.emit("error", Object.assign(new Error("mock spawn failure"), { code: ErrorCode }));
				Child.emit("close", -1, null);
			}
			const Result = await Failed;
			Assert.equal(Result.Kind, "spawnError");
			Assert.equal(Result.ErrorCode, ErrorCode);
			// 最低予約量さえ残れば拒否される大きさで，返却と正常経路を検査する
			IsFailing = false;
			const Count = Children.length, Next = RunFormatter("mock", Large, "spawn-recovered", "c", 128, Cancellation().Token, Channel);
			Assert.equal(Children.length, Count + 1);
			Children.at(-1).emit("close", 0, null);
			Assert.equal((await Next).Kind, "completed");
		}
	} finally {
		ChildProcess.spawn = OriginalSpawn;
	}
	// 終了
	return;
}

/**
 * 原因から分けた対処が，主診断と同じドキュメント・範囲へ付く事を検査する
 * @param Doc 対象ドキュメント
 * @param Diagnostic 主診断
 * @param Remedy 手で定めた対処
 * @throws AssertionError 対処の本文又は位置が契約と異なる場合
 */
function VerifyRemedy(Doc, Diagnostic, Remedy) {
	// 関連情報の本文と，主診断との位置の一致の照合
	const Related = Diagnostic.relatedInformation;
	Assert.equal(Related.length, 1);
	Assert.equal(Related[0].message, Remedy);
	Assert.strictEqual(Related[0].location.uri, Doc.uri);
	Assert.strictEqual(Related[0].location.range, Diagnostic.range);
	// 終了
	return;
}

/**
 * 子プロセスの直列起動と，待機中の取消が枠を消費しない事を検査する
 * 要求数 N に対し O(N)（同じドキュメントの差替には固定長のキーを使う）
 * @param Channel 記録先
 * @return 検査の完了
 * @throws AssertionError 起動数・取消・差替又は待機上限が契約と異なる場合
 */
async function VerifyConcurrency(Channel) {
	// 直列起動を観測する模擬子プロセスの準備
	const OriginalSpawn = ChildProcess.spawn, Children = [];
	let Active = 0, Max = 0;
	// 起動回数と終了通知をテスト側で管理する模擬起動操作
	ChildProcess.spawn = () => {
		// 標準入出力と終了通知の発行元の準備
		const Child = new EventEmitter;
		Child.stdout = new EventEmitter;
		Child.stderr = new EventEmitter;
		Child.stdin = new EventEmitter;
		Child.stdin.end = () => {};
		// 停止要求を受けて終了通知を発行する模擬操作
		Child.kill = () => {
			// 要求に対応する終了の発行
			Child.Finish(null, "SIGTERM");
			// 停止要求を受理した結果の返戻
			return true;
		};
		// 重複を抑止して閉鎖を通知する終了操作
		Child.Finish = (Code, Signal) => {
			// 閉済の子プロセスの場合の終了
			if(Child.IsClosed) return;
			Child.IsClosed = true;
			--Active;
			Child.emit("close", Code, Signal);
			// 終了
			return;
		};
		++Active;
		Max = Math.max(Max, Active);
		Children.push(Child);
		// 起動済の模擬子プロセスの返戻
		return Child;
	};
	try {
		// 通知が非同期でも，取消済要求は起動・購読・先行要求の取消を行わない
		let Subscriptions = 0;
		const AlreadyCancelled = {
			isCancellationRequested: true,
			onCancellationRequested: Callback => {
				// 遅延した取消通知の購読
				++Subscriptions;
				const Timer = setTimeout(Callback, 0);
				// 購読解除手段の返戻
				return { dispose: () => clearTimeout(Timer) };
			}
		};
		Assert.equal(
			(await RunFormatter("mock", Buffer.from("int x;\n"), "first", "c", 128, AlreadyCancelled, Channel)).Kind,
			"cancelled"
		);
		Assert.equal(Children.length, 0);
		Assert.equal(Subscriptions, 0);
		const Src = Buffer.from("int x;\n"), First = RunFormatter("mock", Src, "first", "c", 128, Cancellation().Token, Channel);
		const Second = RunFormatter("mock", Src, "second", "c", 128, Cancellation().Token, Channel), Cancelled = Cancellation();
		for(const Key of ["first", "second"]) {
			Assert.equal((await RunFormatter("mock", Src, Key, "c", 128, AlreadyCancelled, Channel)).Kind, "cancelled");
		}
		Assert.equal(Children.length, 1);
		Assert.equal(Active, 1);
		Assert.equal(Subscriptions, 0);
		// 購読中に状態が変わり，通知の届く前に起動し得る経路の確認
		let IsDisposed = false;
		const Changed = {
			isCancellationRequested: false,
			onCancellationRequested: () => {
				// 通知前の取消状態の更新
				Changed.isCancellationRequested = true;
				// 解放の観測手段の返戻
				return { dispose: () => IsDisposed = true };
			}
		};
		Assert.equal((await RunFormatter("mock", Src, "changed", "c", 128, Changed, Channel)).Kind, "cancelled");
		Assert(IsDisposed);
		const Waiting = RunFormatter("mock", Src, "waiting", "c", 128, Cancelled.Token, Channel);
		const Fourth = RunFormatter("mock", Src, "fourth", "c", 128, Cancellation().Token, Channel);
		Cancelled.Cancel();
		Assert.equal((await Waiting).Kind, "cancelled");
		Assert.equal(Active, 1);
		Assert.equal(Max, 1);
		Assert.equal(Children.length, 1);
		Children[0].Finish(0, null);
		await new Promise(Resolve => setImmediate(Resolve));
		Assert.equal(Active, 1);
		Assert.equal(Max, 1);
		Assert.equal(Children.length, 2);
		Children[1].Finish(0, null);
		Children[2].Finish(0, null);
		for(const Result of await Promise.all([First, Second, Fourth])) {
			Assert.equal(Result.Kind, "completed");
			Assert.equal(Result.Code, 0);
		}
		// 先頭を待機させた儘後続を差し替え，取消済入力が列へ蓄積しない事を検査する
		const ChildAt = Children.length, Blocker = RunFormatter("mock", Src, "blocker", "c", 128, Cancellation().Token, Channel);
		const Fixed = RunFormatter("mock", Src, "fixed", "c", 128, Cancellation().Token, Channel), Replaced = [];
		let Latest = RunFormatter("mock", Src, "repeated", "c", 128, Cancellation().Token, Channel);
		for(let Idx = 0; Idx < 256; ++Idx) {
			Replaced.push(Latest);
			Latest = RunFormatter("mock", Src, "repeated", "c", 128, Cancellation().Token, Channel);
		}
		for(const Result of await Promise.all(Replaced)) Assert.equal(Result.Kind, "cancelled");
		Assert.equal(Active, 1);
		Assert.equal(Children.length, ChildAt + 1);
		// Save All 相当の１２件を待機させ，総量内の要求を件数で落とさない
		const Queued = [];
		for(let Idx = 0; Idx < 12; ++Idx) {
			Queued.push(RunFormatter("mock", Src, `queued-${Idx}`, "c", 128, Cancellation().Token, Channel));
		}
		Queued.push(RunFormatter("mock", Buffer.alloc(MaxInputBytes - 15360), "large", "c", 128, Cancellation().Token, Channel)); // 待機列へ追加する入力の余裕を 15 KiB にする
		Assert.equal((await RunFormatter("mock", Buffer.alloc(1), "excess", "c", 128, Cancellation().Token, Channel)).Kind, "busy");
		Assert.equal(Active, 1);
		Assert.equal(Max, 1);
		for(let Idx = ChildAt; Idx < Children.length; ++Idx) Children[Idx].Finish(0, null);
		for(const Result of await Promise.all([Blocker, Fixed, Latest, ...Queued])) {
			Assert.equal(Result.Kind, "completed");
			Assert.equal(Result.Code, 0);
		}
	} finally {
		for(let Idx = 0; Idx < Children.length; ++Idx) Children[Idx].Finish(0, null);
		ChildProcess.spawn = OriginalSpawn;
	}
	// 終了
	return;
}

/**
 * 取消・出力超過と，終了確認後だけの実行枠の返却を検査する
 * 受信出力の総バイト数 B と要求数 N に対し O(B + N)
 * @param Channel 記録先
 * @return 検査の完了
 * @throws AssertionError 停止・終了確認・上限又は失敗の受渡が契約と異なる場合
 */
async function VerifyForcedTermination(Channel) {
	// 停止要求と終了猶予を観測する模擬子プロセスの準備
	const OriginalSpawn = ChildProcess.spawn, OriginalSetTimeout = global.setTimeout, OriginalClearTimeout = global.clearTimeout;
	const Children = [], Timers = [];
	// 起動回数と終了通知をテスト側で管理する模擬起動操作
	ChildProcess.spawn = () => {
		// 標準入出力と終了通知の発行元の準備
		const Child = new EventEmitter;
		Child.stdout = new EventEmitter;
		Child.stderr = new EventEmitter;
		Child.stdin = new EventEmitter;
		Child.stdin.end = () => {};
		Child.Signals = [];
		Child.IsKillSuccessful = true;
		// 終了通知と独立して停止要求を記録する模擬操作
		Child.kill = Signal => {
			// 受け取った停止要求の記録
			Child.Signals.push(Signal ?? "SIGTERM");
			// 停止要求を送信出来たかの返戻（終了通知は別に発行する）
			return Child.IsKillSuccessful;
		};
		// 重複を抑止して閉鎖を通知する終了操作
		Child.Finish = (Code, Signal) => {
			// 閉済の子プロセスの場合の終了
			if(Child.IsClosed) return;
			Child.IsClosed = true;
			Child.emit("close", Code, Signal);
			// 終了
			return;
		};
		Children.push(Child);
		// 起動済の模擬子プロセスの返戻
		return Child;
	};
	// 時計を進めずに終了猶予を保持する予約操作
	global.setTimeout = (Callback, Delay) => {
		// 解除状態を持つ予約の保持
		const Timer = { Callback, Delay, IsCleared: false };
		Timers.push(Timer);
		// 制御可能な終了猶予の返戻
		return Timer;
	};
	// 予約の解除を記録する模擬操作
	global.clearTimeout = Timer => {
		// 終了猶予の解除記録
		Timer.IsCleared = true;
		// 終了
		return;
	};
	try {
		const Src = Buffer.from("int x;\n");
		Assert.equal(MaxInputBytes, 0X1000000);
		// リソース不足の判定は CLI へ委ね，其の失敗理由と終了状態を其の儘伝える（整形仕様 10.1）
		const Rejected = RunFormatter("mock", Src, "memory", "c", 128, Cancellation().Token, Channel);
		const MemoryError =
		"Error: formatting could not be completed (out of memory or execution resources), left unchanged: <stdin>\n";
		Children[0].stdout.emit("data", Buffer.from("unaccepted candidate"));
		Children[0].stderr.emit("data", Buffer.from(MemoryError));
		Children[0].Finish(1, null);
		const Rejection = await Rejected;
		Assert.equal(Rejection.Kind, "completed");
		Assert.equal(Rejection.Code, 1);
		Assert.equal(Rejection.Stdout.length, 0);
		Assert.equal(Rejection.Stderr, MemoryError);
		Assert.equal(Timers.length, 0, "extension added a whole-format timeout");
		// 標準エラー上限は受信片に依らず，完全な行だけを残す（整形仕様 9.2）
		const StderrMax = 0X400000, CompleteLine = Buffer.from("[warn] <stdin>:1:1: Violation: Replace `NULL` with `nullptr`\n");
		const PartialLine = Buffer.from("[warn] <stdin>:1:1: Review: Replace `NULL` with ");
		// 各受信片の並びは到着順を表す為，内側の順を保持
		const StderrCases = [
			{ Chunks: [Buffer.alloc(StderrMax, 10), Buffer.from("[notice] extra\n")], Expected: StderrMax },
			{
				Chunks: [Buffer.alloc(StderrMax - PartialLine.length, 10), PartialLine, Buffer.from("x")],
				Expected: StderrMax - PartialLine.length
			},
			{ Chunks: [CompleteLine, Buffer.alloc(StderrMax, 120), Buffer.from("\n")], Expected: CompleteLine.length },
			{ Chunks: [CompleteLine.subarray(0, 7), CompleteLine.subarray(7)], Expected: CompleteLine.length }
		];
		for(const Fixture of StderrCases) {
			const ChildAt = Children.length, Logs = [];
			const Pending = RunFormatter("mock", Src, "stderr", "c", 128, Cancellation().Token, { appendLine: Msg => Logs.push(Msg) });
			for(const Chunk of Fixture.Chunks) Children[ChildAt].stderr.emit("data", Chunk);
			Children[ChildAt].Finish(0, null);
			const Result = await Pending;
			Assert.equal(Result.Kind, "completed");
			Assert.equal(Buffer.byteLength(Result.Stderr, "utf8"), Fixture.Expected);
			Assert.equal(Result.Stderr.endsWith("\n"), true);
			Assert.equal(Logs.length, Fixture.Chunks.reduce((Total, Chunk) => Total + Chunk.length, 0) > StderrMax ? 1 : 0);
		}
		// 不正な UTF-8 のバイトだけを置換し，診断の改行と正常な U+FFFD は保つ
		{
			const ChildAt = Children.length;
			const Pending = RunFormatter("mock", Src, "invalid-diagnostic", "c", 128, Cancellation().Token, Channel);
			Children[ChildAt].stderr.emit("data", Buffer.from([0XC0, 0X80, 0XED, 0XA0, 0X80, 0XEF, 0XBF, 0XBD, 0XA]));
			Children[ChildAt].Finish(0, null);
			Assert.equal((await Pending).Stderr, "?????�\n");
		}
		// 停止要求の成否に依らず，遅い `close` 迄枠を返さない
		for(const IsKillSuccessful of [false, true]) {
			const ChildAt = Children.length, TimerAt = Timers.length, Cancelled = Cancellation();
			const Stopped = RunFormatter("mock", Src, "stopped", "c", 128, Cancelled.Token, Channel);
			Children[ChildAt].IsKillSuccessful = IsKillSuccessful;
			const Waiting = RunFormatter("mock", Src, "waiting-after-cancellation", "c", 128, Cancellation().Token, Channel);
			Assert.equal(Children.length, ChildAt + 1);
			Assert.equal(Timers.length, TimerAt, "running a formatter added a deadline");
			Cancelled.Cancel();
			Assert.deepEqual(Children[ChildAt].Signals, ["SIGTERM"]);
			Assert.equal(Timers.length, TimerAt + 1);
			Assert.equal(Timers[TimerAt].Delay, 1000);
			Timers[TimerAt].Callback();
			Assert.deepEqual(Children[ChildAt].Signals, ["SIGTERM", "SIGKILL"]);
			Assert.equal((await Stopped).Kind, "cancelled");
			Assert.equal(Children.length, ChildAt + 1, "slot was returned before actual child exit");
			Children[ChildAt].Finish(null, "SIGKILL");
			Assert.equal(Children.length, ChildAt + 2, "confirmed exit did not return the slot");
			Children[ChildAt + 1].Finish(0, null);
			const Completed = await Waiting;
			Assert.equal(Completed.Kind, "completed");
			Assert.equal(Completed.Code, 0);
		}
		// 出力は入力の８倍へ広げず，16 MiB の境界と其の直後を検査する（整形仕様 10.1）
		const ChildAt = Children.length, TimerAt = Timers.length;
		const Output = RunFormatter("mock", Buffer.alloc(0X400000, 97), "output", "json", 128, Cancellation().Token, Channel);
		const Waiting = RunFormatter("mock", Src, "waiting-after-overflow", "c", 128, Cancellation().Token, Channel);
		Children[ChildAt].stdout.emit("data", Buffer.alloc(MaxInputBytes));
		Assert.equal(Timers.length, TimerAt);
		Assert.deepEqual(Children[ChildAt].Signals, []);
		Children[ChildAt].stdout.emit("data", Buffer.from("x"));
		Assert.deepEqual(Children[ChildAt].Signals, ["SIGTERM"]);
		Assert.equal(Timers.length, TimerAt + 1);
		Assert.equal(Timers[TimerAt].Delay, 1000);
		Assert.equal(Children.length, ChildAt + 1);
		Children[ChildAt].Finish(null, "SIGTERM");
		Assert.equal((await Output).Kind, "overflow");
		Assert.equal(Timers[TimerAt].IsCleared, true);
		Assert.equal(Children.length, ChildAt + 2);
		Children[ChildAt + 1].Finish(0, null);
		Assert.equal((await Waiting).Kind, "completed");
	} finally {
		for(let Idx = 0; Idx < Children.length; ++Idx) Children[Idx].Finish(0, null);
		ChildProcess.spawn = OriginalSpawn;
		global.setTimeout = OriginalSetTimeout;
		global.clearTimeout = OriginalClearTimeout;
	}
	// 終了
	return;
}

/**
 * ２バイトの文字のバイト列を，標準の `TextDecoder` の読みから逆引きする表を作る
 * 先頭と後続のバイトの組の数 P に対して O(P)
 * @param Label `TextDecoder` のエンコーディング名
 * @param Leads ２バイトの文字の先頭のバイトの範囲
 * @param Trails ２バイトの文字の後続のバイトの範囲
 * @return 文字から其のバイト列への対応
 */
function DoubleByteTable(Label, Leads, Trails) {
	// 先頭と後続の全ての組のデコードと，最初に現れたバイト列の記録
	const Decoder = new TextDecoder(Label, { fatal: false }), Table = new Map;
	for(let Lead = Leads[0]; Lead <= Leads[1]; ++Lead) for(let Trail = Trails[0]; Trail <= Trails[1]; ++Trail) {
		const Text = Decoder.decode(Buffer.from([Lead, Trail]));
		if(Text.length === 1 && Text !== "\uFFFD" && !Table.has(Text)) Table.set(Text, Buffer.from([Lead, Trail]));
	}
	// 逆引きの表の返戻
	return Table;
}

/**
 * VS Code の `workspace.encode`・`workspace.decode` に代わり，検査で使うエンコーディングでエンコード・デコードする
 * VS Code と同じく，表せない文字は `?` へ置き換え，UTF-8 の BOM はデコードで除く
 * 初回の表の構築を除き，本文長 N に対して O(N)
 * @return エンコーディング名毎のエンコードとデコードの操作
 */
function DocumentCodecs() {
	// ２バイトのエンコーディングの逆引きの表（`Shift_JIS` は先頭のバイトが 0x81〜0x9F の文字だけをエンコードする）
	const Tables = new Map;
	const DoubleByte = (Name, Label, Leads, Trails) => {
		// 表の初回の構築とエンコード・デコードの操作
		const Table = () => Tables.get(Name) ?? Tables.set(Name, DoubleByteTable(Label, Leads, Trails)).get(Name);
		return {
			Encode:
			Text => Buffer.concat(Array.from(Text, Char => Char < "\x80" ? Buffer.from(Char) : Table().get(Char) ?? Buffer.from("?"))),
			Decode: Bytes => new TextDecoder(Label).decode(Bytes)
		};
	};
	const Bom = Buffer.from([0XEF, 0XBB, 0XBF]);
	const Utf8 = Bytes => Buffer.from(Bytes.subarray(Bom.equals(Bytes.subarray(0, 3)) ? 3 : 0)).toString("utf8");
	// 対応するエンコーディング名と操作の返戻
	return new Map(
		[
			["utf8", { Encode: Text => Buffer.from(Text), Decode: Utf8 }],
			["utf8bom", { Encode: Text => Buffer.concat([Bom, Buffer.from(Text)]), Decode: Utf8 }],
			[
				"iso88591",
				{
					Encode: Text => Buffer.from(Array.from(Text, Char => Char.codePointAt(0) > 0XFF ? "?" : Char).join(""), "latin1"),
					Decode: Bytes => Buffer.from(Bytes).toString("latin1")
				}
			],
			[
				"utf16le",
				{
					Encode: Text => Buffer.concat([Buffer.from([0XFF, 0XFE]), Buffer.from(Text, "utf16le")]),
					Decode: Bytes => Buffer.from(Bytes.subarray(Bytes[0] === 0XFF && Bytes[1] === 0XFE ? 2 : 0)).toString("utf16le")
				}
			],
			["shiftjis", DoubleByte("shiftjis", "shift_jis", [0X81, 0X9F], [0X40, 0XFC])],
			["gbk", DoubleByte("gbk", "gbk", [0X81, 0XFE], [0X40, 0XFE])]
		]
	);
}

/**
 * ドキュメント変更・言語の受渡・告知と失敗の診断を検査する
 * テストケースの本文と診断の総バイト数 B に対し O(B)
 * @param LanguageIds 拡張機能の宣言の言語
 * @param Channel 記録先
 * @param Binary 拡張機能が組み立てた入力を渡す検査対象のフォーマッター
 * @return 検査の完了
 * @throws AssertionError 編集・言語又は診断が契約と異なる場合
 * @throws Error 生成済の拡張機能を読み込めない場合，又は初期化・購読解除が失敗する場合
 * @throws SyntaxError 読み込んだ拡張機能の構文が対象の実行環境で読めない場合
 */
async function VerifyChangedDocument(LanguageIds, Channel, Binary) {
	// 実際の整形プロバイダーへ渡すドキュメントと，旧診断を持つ診断集合の準備
	const Uri = { toString: () => "file:///changed.c" }, Stored = new Map;
	let Text = "int x;\n", Provider, ResolveRun, QueuedResult, Changed, Closed, Configured = 128, HasBinary = true;
	const LangArgs = [], Notices = [], Notifications = [], Commands = [], Settings = [], Selectors = [], Binaries = [], Widths = [];
	let Selection, LastInput, RelativeName = "folder/日本語\u202E.c";
	const Codecs = DocumentCodecs(), CodecCalls = [];
	let CodecFailure; // 模擬のエンコード又はデコードが投げる，公開の契約で種別を判定出来ない例外（操作名と例外の組）
	const Doc = {
		uri: Uri,
		fileName: "changed.c",
		languageId: "c",
		encoding: "utf8",
		eol: 1,
		version: 1,
		lineCount: 2,
		getText: () => Text,
		positionAt: At => At,
		lineAt: Row => ({ text: Text.split("\n")[Row] }),
		getWordRangeAtPosition: Position => {
			// 対象位置を含む語の探索
			for(const Match of Text.split("\n")[Position.line].matchAll(/[\p{L}_][\p{L}\p{N}_]*/gu)) {
				if(Match.index <= Position.character && Position.character < Match.index + Match[0].length) {
					// 対象位置を含む語の範囲の返戻
					return new Vscode.Range(
						new Vscode.Position(Position.line, Match.index),
						new Vscode.Position(Position.line, Match.index + Match[0].length)
					);
				}
			}
			// 語でない位置の返戻
			return undefined;
		}
	};
	const Disposable = { dispose: () => {} };
	// 子プロセスの結果を起動済の要求へ返し，エンコードの待機で未起動なら起動時に返す
	const Complete = Result => {
		// 起動済の要求への返戻又は起動時迄の保持
		if(!ResolveRun) QueuedResult = Result;
		else ResolveRun(Result);
		ResolveRun = undefined;
		// 終了
		return;
	};
	// エンコード・デコードの待機を終えて子プロセスの起動又は見送迄進める
	const Settle = () => new Promise(Resolve => setImmediate(Resolve));
	const Diagnostics =
	{ delete: Key => Stored.delete(Key.toString()), set: (Key, Val) => Stored.set(Key.toString(), Val), dispose: () => {} };
	// VS Code の登録境界の模擬とプロバイダーの取得
	const Preferences = new Map;
	const Vscode = {
		Location: function(Uri, Range) {
			// 模擬する位置の保持
			this.uri = Uri;
			this.range = Range;
			// 終了
			return;
		},
		DiagnosticRelatedInformation: function(Location, Message) {
			// 関連診断の位置と本文の保持
			this.location = Location;
			this.message = Message;
			// 終了
			return;
		},
		ConfigurationTarget: { Global: 1 },
		EndOfLine: { LF: 1, CRLF: 2 },
		DiagnosticSeverity: { Error: 0, Warning: 1, Information: 2 },
		// 警告本文と対象範囲を保持する模擬診断の構築操作
		Diagnostic: function(Range, Message, Severity) {
			// 警告の範囲・本文・重要度の保持
			this.range = Range;
			this.message = Message;
			this.severity = Severity;
			// 終了
			return;
		},
		// ドキュメントの行・桁を保持する模擬位置の構築操作
		Position: function(Line, Character) {
			// 位置の保持
			this.line = Line;
			this.character = Character;
			// 終了
			return;
		},
		// 編集の開始・終了位置を保持する模擬範囲の構築操作
		Range: function(Start, End) {
			// 範囲の保持
			this.start = Start;
			this.end = End;
			// 終了
			return;
		},
		TextEdit: { replace: (Range, NewText) => ({ range: Range, newText: NewText }), setEndOfLine: NewEol => ({ newEol: NewEol }) },
		window: {
			createOutputChannel: () => ({ ...Channel, appendLine: Msg => Notices.push(Msg), dispose: () => {} }),
			showWarningMessage: (Msg, ...Items) => {
				// 警告の通知内容の記録
				Notifications.push({ Level: "warning", Msg, Items });
				return Promise.resolve(Selection);
			},
			showInformationMessage: (Msg, ...Items) => {
				// 情報の通知内容の記録
				Notifications.push({ Level: "information", Msg, Items });
				return Promise.resolve(Selection);
			},
			showErrorMessage: (Msg, ...Items) => {
				// エラーの通知内容の記録
				Notifications.push({ Level: "error", Msg, Items });
				return Promise.resolve(Selection);
			},
			showTextDocument: Document => {
				// 表示するドキュメントの照合
				Assert.equal(Document, Doc);
				return Promise.resolve();
			}
		},
		commands: {
			executeCommand: (...Args) => {
				// コマンドの呼出内容の記録
				Commands.push(Args);
				return Promise.resolve();
			}
		},
		languages: {
			createDiagnosticCollection: () => Diagnostics,
			// 登録されたドキュメントの整形プロバイダーを取得する模擬操作
			registerDocumentFormattingEditProvider: (Languages, Registered) => {
				// プロバイダーの保持
				Provider = Registered;
				Selectors.push(...Languages);
				// 登録解除手段の返戻
				return Disposable;
			}
		},
		workspace: {
			getConfiguration: (Name, Scope) => {
				// 設定の読取対象の記録
				Settings.push([Name, Scope]);
				// 設定の読取と，復元出来る通知設定の更新手段の返戻
				return {
					get: (Key, Fallback) => Key === "chars" ? Configured : Preferences.get(Key) ?? Fallback,
					update: (Key, Value, Target) => {
						// 設定の保存先と更新値の照合
						Assert.equal(Target, 1);
						Preferences.set(Key, Value);
						// 設定更新完了の返戻
						return Promise.resolve();
					}
				};
			},
			asRelativePath: Uri => Uri.toString() === "untitled:other.c" ? "other.c" : RelativeName,
			// 保存時と同じエンコーディングの指定だけを受け取る模擬のエンコード・デコード
			encode: (Content, Options) => {
				// 指定の記録と照合
				CodecCalls.push(["encode", Options]);
				Assert.deepEqual(Object.keys(Options), ["encoding"]);
				// 検査が指定した例外の返戻
				if(CodecFailure?.[0] === "encode") return Promise.reject(CodecFailure[1]);
				// エンコードした本文の返戻
				return Promise.resolve(new Uint8Array(Codecs.get(Options.encoding).Encode(Content)));
			},
			decode: (Content, Options) => {
				// 指定と本文の型の記録と照合
				CodecCalls.push(["decode", Options]);
				Assert.deepEqual(Object.keys(Options), ["encoding"]);
				Assert(Content instanceof Uint8Array);
				// 検査が指定した例外の返戻
				if(CodecFailure?.[0] === "decode") return Promise.reject(CodecFailure[1]);
				// VS Code 1.100 と同じく，UTF-16 以外で先頭の 512 バイトに NUL を含む本文をバイナリーとして拒否する
				if(Options.encoding !== "utf16le" && Content.subarray(0, 512).includes(0)) {
					// バイナリーの判定の拒否の返戻
					return Promise.reject(
						Object.assign(new Error("Stream is binary but only text is accepted for decoding"), { decodeStreamErrorKind: 1 })
					);
				}
				// デコードした本文の返戻
				return Promise.resolve(Codecs.get(Options.encoding).Decode(Content));
			},
			onDidCloseTextDocument: Listener => {
				// ドキュメントの閉鎖通知の保持
				Closed = Listener;
				return Disposable;
			},
			// 本文の変更を通知する購読を保持する模擬操作
			onDidChangeTextDocument: Listener => {
				// 編集の適用を知らせる購読の保持
				Changed = Listener;
				// 登録解除手段の返戻
				return Disposable;
			}
		}
	};
	const Dependencies = {
		vscode: Vscode,
		fs: {
			existsSync: Binary => {
				// 実行ファイルの存在確認の記録
				Binaries.push(Binary);
				return HasBinary;
			},
			chmodSync: () => Assert.fail("activation changed executable permissions")
		},
		path: Path,
		"./FormatterProcess": {
			QueuedRequestCause: "too many formatting requests are queued (16 MiB total)",
			QueuedRequestRemedy: "Format again after current requests finish.",
			ForDisplay,
			MaxInputBytes,
			// 言語の受渡を記録し，完了を手動で発行する模擬整形操作
			RunFormatter: (Binary, Input, Key, Lang, Width, Token, Output) => {
				// 入力と言語・行幅の受渡の記録
				LastInput = Input;
				Widths.push(Width);
				Output.appendLine("process record");
				// 指定された言語の記録
				LangArgs.push(Lang);
				// 制御可能な子プロセス結果の返戻
				return new Promise(
					Resolve => {
						// 起動前に発行した結果の返戻又は子プロセスの完了操作の保持
						if(QueuedResult) Resolve(QueuedResult);
						else ResolveRun = Resolve;
						QueuedResult = undefined;
						// 終了
						return;
					}
				);
			}
		}
	};
	// 生成済拡張機能の独立文脈での読込と公開入口からの登録
	const Filename = Path.resolve(__dirname, "../vscode-extension/out/Extension.js");
	const Context = { extension: { id: "foogoo.shavefmt" }, extensionPath: Path.dirname(Filename), subscriptions: [] };
	(await LoadTestModule(Filename, Dependencies)).activate(Context);
	try {
		// リソース不足の固定文はパスの有無に依らず同じ失敗診断へ対応付ける
		for(const Suffix of ["", ", left unchanged: <stdin>"]) {
			const Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			Complete(
				{
					Kind: "completed",
					Code: 1,
					Stdout: Buffer.alloc(0),
					Stderr: `Error: formatting could not be completed (out of memory or execution resources)${Suffix}\n`
				}
			);
			Assert.equal((await Pending).length, 0);
			Assert.equal(
				Notifications.at(-1).Msg,
				"Shave Format: folder/日本語?.c: Formatting was not applied: out of memory or execution resources." +
				" Retry after releasing memory or execution resources; report persistent failures with the formatter version."
			);
			Assert(Stored.has(Uri.toString()), "failure diagnostic missing");
			const Failure = Stored.get(Uri.toString())[0];
			Assert.equal(Failure.message, "Formatting was not applied: out of memory or execution resources.");
			VerifyRemedy(
				Doc,
				Failure,
				"Retry after releasing memory or execution resources; report persistent failures with the formatter version."
			);
			Assert.equal(Failure.severity, 1);
			Assert.equal(Failure.source, "shavefmt");
			Assert(Notifications.at(-1).Items.includes("Report Issue"));
			Assert.equal(Failure.range.start.line, 0);
			Assert.equal(Failure.range.start.character, 0);
			Assert.equal(Failure.range.end.line, 0);
			Assert.equal(Failure.range.end.character, Doc.lineAt(0).text.length);
		}
		Assert.equal(Notifications.length, 1);
		// 登録は通常のファイルと未保存のドキュメントに限る
		Assert(Selectors.length);
		Assert.deepEqual(Array.from(new Set(Selectors.map(Item => Item.language))), Array.from(LanguageIds));
		Assert(Selectors.every(Item => ["file", "untitled"].includes(Item.scheme)));
		for(const Language of new Set(Selectors.map(Item => Item.language))) {
			Assert.deepEqual(Selectors.filter(Item => Item.language === Language).map(Item => Item.scheme), ["file", "untitled"]);
		}
		// 設定はドキュメントの言語別設定を読み，不正値は１度だけ知らせる
		Selection = "Open Settings";
		for(const Value of [-1, "40", 40, 0]) {
			Configured = Value;
			const Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			Complete({ Kind: "completed", Code: 0, Stdout: Buffer.from(Text), Stderr: "" });
			Assert.equal((await Pending).length, 0);
			Assert.equal(Settings.at(-1)[1], Doc);
			Assert.equal(Widths.at(-1), typeof Value === "number" && Value > -1 ? Value : 128);
		}
		Assert.equal(Notifications.filter(Item => Item.Msg.includes("shavefmt.chars")).length, 1);
		Assert(Commands.some(Args => Args[0] === "workbench.action.openSettings" && Args[1] === "shavefmt.chars"));
		Configured = 128;
		Selection = undefined;
		// 全対応言語の共通入口と，UTF-16 の端・連続する不正な対を確認する
		for(
			const [Language, Original] of [
				...Array.from(LanguageIds, Language => [Language, "const  x = \"\uD800\";\n"]),
				...[
					"\uD800",
					"\uDBFF",
					"\uDC00",
					"\uDFFF",
					"x\uD800",
					"\uDC00x",
					"\uD800\uD800",
					"\uDC00\uDC00",
					"\uDC00\uD800",
					"\uD800x\uDC00"
				].map(Value => ["javascript", Value])
			]
		) {
			Text = Original;
			Doc.languageId = Language;
			const Before = Widths.length, Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			Assert.equal((await Pending).length, 0);
			Assert.equal(Widths.length, Before, "unpaired surrogate was sent to the formatter");
			Assert.equal(Doc.getText(), Original);
			const Diagnostic = Stored.get(Uri.toString())[0];
			Assert.equal(Diagnostic.message, "Formatting was skipped: unpaired UTF-16 surrogate.");
			Assert.equal(Diagnostic.severity, 2);
			VerifyRemedy(Doc, Diagnostic, "Replace unpaired UTF-16 surrogates with the intended Unicode characters and retry.");
			Assert(
				Notifications.at(-1).Msg.endsWith(
					"Formatting was skipped: unpaired UTF-16 surrogate." +
					" Replace unpaired UTF-16 surrogates with the intended Unicode characters and retry."
				)
			);
		}
		// 正常な対・境界の BMP 文字・元からの置換文字・ASCII のエスケープは，保存時と同じバイト列で送信出来る
		for(const Original of ["\uD800\uDC00", "\uDBFF\uDFFF", "\uD7FF\uE000", "\uFFFD", "\\uD800\\uDC00", ""]) {
			Text = Original;
			const Before = Widths.length, Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			await Settle();
			Assert.equal(Widths.length, Before + 1);
			Assert(LastInput.equals(Buffer.from(Original, "utf8")));
			Assert.equal(
				JSON.stringify(CodecCalls.slice(-2)),
				JSON.stringify([["encode", { encoding: "utf8" }], ["decode", { encoding: "utf8" }]])
			);
			Complete({ Kind: "completed", Code: 0, Stdout: Buffer.from(Original, "utf8"), Stderr: "" });
			Assert.equal((await Pending).length, 0);
			Assert.equal(Stored.get(Uri.toString()).length, 0);
		}
		Text = "int x;\n";
		Doc.languageId = "c";
		// BOM 付のドキュメントは保存時と同じく BOM の後へ本文の U+FEFF を置き，見送の返戻でも BOM を編集へ混ぜない
		Doc.encoding = "utf8bom";
		for(const Count of [1, 2]) {
			Text = "\uFEFF".repeat(Count) + "int count;\n";
			const Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			await Settle();
			Assert.equal(LastInput.toString("utf8"), "\uFEFF".repeat(Count + 1) + "int count;\n");
			Complete(
				{
					Kind: "completed",
					Code: 0,
					Stdout: Buffer.from("\uFEFF".repeat(Count + 1) + "int count;\n"),
					Stderr: "[skip] <stdin>:1:4: parser could not read the source\n" +
					"[notice] <stdin>:1:4: input syntax error; correct the input syntax before retrying\n"
				}
			);
			Assert.equal((await Pending).length, 0);
			Assert.equal(Doc.getText(), "\uFEFF".repeat(Count) + "int count;\n");
			const Diagnostic = Stored.get(Uri.toString())[0];
			Assert.equal(Diagnostic.range.start.character, 0);
			Assert.equal(Diagnostic.range.end.character, 1);
			Assert.equal(Diagnostic.message, "Formatting was skipped: input syntax error.");
			VerifyRemedy(Doc, Diagnostic, "Correct the input syntax before retrying.");
		}
		// BOM 付の入力全体の見送の位置は BOM の３バイトを除いて読み，BOM 無の出力が本文と同一の成功の警告の位置は其の儘読む
		Text = "int  count; // \u00E9\n";
		const Whole = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
		await Settle();
		Assert.equal(LastInput.toString("utf8"), "\uFEFF" + Text);
		Complete(
			{
				Kind: "completed",
				Code: 0,
				Stdout: Buffer.concat([Buffer.from([0XEF, 0XBB, 0XBF]), Buffer.from(Text)]),
				Stderr: "[skip] <stdin>:1:6: unsupported encoding\n"
			}
		);
		Assert.equal((await Whole).length, 0);
		Assert.equal(Stored.get(Uri.toString())[0].range.start.character, 0);
		const Unchanged = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
		Complete({ Kind: "completed", Code: 0, Stdout: Buffer.from(Text), Stderr: "[warn] <stdin>:1:6: Violation: alpha\n" });
		Assert.equal((await Unchanged).length, 0);
		Assert.equal(Stored.get(Uri.toString())[0].range.start.character, 5);
		// BOM 無のドキュメントは ASCII 以外を含む本文にも BOM を付けずに渡し，入力全体の見送の位置を其の儘読む
		Doc.encoding = "utf8";
		const Plain = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
		await Settle();
		Assert(LastInput.equals(Buffer.from(Text)));
		Complete({ Kind: "completed", Code: 0, Stdout: Buffer.from(Text), Stderr: "[skip] <stdin>:1:6: unsupported encoding\n" });
		Assert.equal((await Plain).length, 0);
		Assert.equal(Stored.get(Uri.toString())[0].range.start.character, 5);
		// 保存時のエンコーディングのバイト列を実際のフォーマッターへ渡し，宣言の読みで整形した出力を同じエンコーディングで読む（整形仕様 5.1）
		// `Shift_JIS` 系・GBK を宣言する Ruby は値の `\` を保ち，UTF-8 の別名を宣言する Python は BOM 無で受理し，BOM と併存すれば CPython と同じく見送る
		// UTF-16 の BOM で読む C# の出力は BOM 無の UTF-8 で読む
		for(
			const [LanguageId, Encoding, Original, Expected] of [
				["python", "iso88591", "# -*- coding: latin-1 -*-\nx=1\n", "# -*- coding: latin-1 -*-\nx = 1\n"],
				["css", "iso88591", "@charset \"iso-8859-1\";\na{color:red}\n", "@charset \"iso-8859-1\";\n\na {\n\tcolor: red;\n}\n"],
				["python", "iso88591", "# -*- coding: latin-1 -*-\nx=\"\u00E9\"\n", "# -*- coding: latin-1 -*-\nx = \"\u00E9\"\n"],
				[
					"css",
					"iso88591",
					"@charset \"iso-8859-1\";\na{content:\"\u00E9\"}\n",
					"@charset \"iso-8859-1\";\n\na {\n\tcontent: \"\u00E9\";\n}\n"
				],
				["ruby", "shiftjis", "# encoding: Shift_JIS\ns = '\u8A9E\\n'\n", "# encoding: Shift_JIS\ns = \"\u8A9E\\\\n\"\n"],
				["ruby", "shiftjis", "# -*- coding: cp932 -*-\ns = '\u8A9E\\n'\n", "# -*- coding: cp932 -*-\ns = \"\u8A9E\\\\n\"\n"],
				["ruby", "gbk", "# -*- coding: GBK -*-\ns = '\u8A9E\\n'\n", "# -*- coding: GBK -*-\ns = \"\u8A9E\\\\n\"\n"],
				...["utf8", "UTF8", "U8", "cp65001"].map(
					Name => ["python", "utf8", `# -*- coding: ${Name} -*-\ns  =  "\u00E9"\n`, `# -*- coding: ${Name} -*-\ns = "\u00E9"\n`]
				),
				["python", "utf8bom", "# -*- coding: utf8 -*-\ns  =  \"\u00E9\"\n", null],
				["csharp", "utf16le", "class  A { }\n", "class A {}\n"]
			]
		) {
			Text = Original;
			Doc.languageId = LanguageId;
			Doc.encoding = Encoding;
			const Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			await Settle();
			Assert(LastInput.equals(Codecs.get(Encoding).Encode(Original)));
			// 拡張機能が組み立てた入力を実際のフォーマッターへ渡し，其の結果を拡張機能へ返す
			Complete(await RunFormatter(Binary, LastInput, "declared", LanguageId, 128, Cancellation().Token, Channel));
			const Edits = await Pending;
			if(Expected) {
				Assert.equal(Edits[0].newText, Expected);
				// 出力は其のエンコーディングでデコードし，同じエンコーディングで再エンコードして元のバイト列と照合する
				const OutputEncoding = { encoding: LanguageId === "csharp" ? "utf8" : Encoding };
				const Decoded = CodecCalls.findLastIndex(Call => Call[0] === "decode");
				Assert.equal(
					JSON.stringify(CodecCalls.slice(Decoded, Decoded + 2)),
					JSON.stringify([["decode", OutputEncoding], ["encode", OutputEncoding]])
				);
				Changed({ document: { ...Doc, version: Doc.version + 1, getText: () => Expected } });
			} else {
				Assert.equal(Edits.length, 0);
				Assert.equal(Stored.get(Uri.toString())[0].message, "Formatting was skipped: unsupported encoding.");
			}
		}
		// 保存すると本文が変わるドキュメントは子プロセスへ渡さず，対処の無い失敗として原文を保つ（整形仕様 2.1）
		for(
			const [Encoding, Original, Cause] of [
				["iso88591", "x = \"語\"\n", "the document encoding cannot represent some characters"],
				["shiftjis", "x = \"é\"\n", "the document encoding cannot represent some characters"],
				["utf8", "﻿x = 1\n", "the document encoding cannot represent some characters"],
				["utf8", "x = \"a\0b\"\n", "VS Code reads text with NUL characters as binary"]
			]
		) {
			Text = Original;
			Doc.languageId = "python";
			Doc.encoding = Encoding;
			Stored.set(Uri.toString(), [{ message: "old diagnostic" }]);
			const Before = Widths.length, Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			await Settle();
			Assert.equal(Widths.length, Before, "a document that saving changes was sent to the formatter");
			Assert.equal((await Pending).length, 0);
			Assert.equal(Doc.getText(), Original);
			const Failure = Stored.get(Uri.toString())[0];
			Assert.equal(Failure.message, `Formatting was not applied: ${Cause}.`);
			Assert.equal(Failure.severity, 1);
			Assert.equal(Failure.relatedInformation, undefined);
			Assert(Notifications.at(-1).Msg.endsWith(`: Formatting was not applied: ${Cause}.`));
			Assert(!Notifications.at(-1).Items.includes("Report Issue"));
		}
		// 先頭の 512 バイトへ NUL を移した出力も VS Code がバイナリーと見做す為，適用しない
		Text = "x=1\n" + "#".repeat(600) + "\n\"\0\"\n";
		Doc.encoding = "utf8";
		const BinaryOutput = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
		await Settle();
		Complete({ Kind: "completed", Code: 0, Stdout: Buffer.from("x = 1\n\"\0\"\n"), Stderr: "" });
		Assert.equal((await BinaryOutput).length, 0);
		Assert.equal(
			Stored.get(Uri.toString())[0].message,
			"Formatting was not applied: VS Code reads text with NUL characters as binary."
		);
		// 公開の契約で種別を判定出来ない例外も外へ出さず，子プロセスへ渡さずに固定の失敗として原文を保つ
		// デコードの例外は公開の契約（バイナリーの内容で例外を投げる）の通りバイナリーと読み，契約に無いエンコードの例外は VS Code の変換の失敗とする
		// 何方もフォーマッターの不具合・パーサーの初期化の失敗・リソース不足・異常終了・出力の上限の何れでもない為，報告の選択肢を出さない
		Text = "x = 1\n";
		for(
			const [Operation, Cause] of [
				["decode", "VS Code reads text with NUL characters as binary"],
				["encode", "VS Code could not convert the text with the document encoding"]
			]
		) {
			// 前の検査の同じ理由の通知を閉鎖で解き，此の失敗の通知を確かめる
			Closed(Doc);
			CodecFailure = [Operation, Object.assign(new Error(`unexpected ${Operation} failure`), { decodeStreamErrorKind: 2 })];
			const Before = Widths.length, Edits = await Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			CodecFailure = undefined;
			Assert.equal(Edits.length, 0);
			Assert.equal(Widths.length, Before, `a document whose ${Operation} failed was sent to the formatter`);
			Assert.equal(Doc.getText(), "x = 1\n");
			Assert.equal(Stored.get(Uri.toString())[0].message, `Formatting was not applied: ${Cause}.`);
			Assert.equal(Stored.get(Uri.toString())[0].relatedInformation, undefined);
			Assert(Notifications.at(-1).Msg.endsWith(`: Formatting was not applied: ${Cause}.`));
			Assert(!Notifications.at(-1).Items.includes("Report Issue"), `${Operation}: Report Issue was offered`);
		}
		// ドキュメントのエンコーディングで不正なバイト列の出力は，置換文字で本文へ入れずに適用しない失敗とする（整形仕様 2.1，5.1）
		// 宣言で読む言語の出力をドキュメントのエンコーディングで開いた場合にも起き，フォーマッターの不具合等の報告の区分に当たらない為，報告の選択肢を出さない
		// `Shift_JIS` の `95 09` は２バイト目が後続のバイトの範囲外で，デコードすると置換文字に為り，再エンコードしても元のバイト列に戻らない
		Text = "int x;\n";
		Doc.languageId = "c";
		Doc.encoding = "shiftjis";
		const InvalidOutput = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
		await Settle();
		Complete({ Kind: "completed", Code: 0, Stdout: Buffer.from([0X69, 0X6E, 0X74, 0X20, 0X95, 0X9, 0X78, 0X3B, 0XA]), Stderr: "" });
		Assert.equal((await InvalidOutput).length, 0);
		Assert.equal(Doc.getText(), "int x;\n");
		Assert.equal(
			JSON.stringify(CodecCalls.slice(CodecCalls.findLastIndex(Call => Call[0] === "decode"))),
			JSON.stringify([["decode", { encoding: "shiftjis" }], ["encode", { encoding: "shiftjis" }]])
		);
		Assert.equal(
			Stored.get(Uri.toString())[0].message,
			"Formatting was not applied: formatter output is not valid in the document encoding."
		);
		Assert.equal(Stored.get(Uri.toString())[0].relatedInformation, undefined);
		Assert(
			Notifications.at(-1).Msg.endsWith(": Formatting was not applied: formatter output is not valid in the document encoding.")
		);
		Assert(!Notifications.at(-1).Items.includes("Report Issue"), "invalid output: Report Issue was offered");
		// 0x80 未満のバイトを複数バイトの文字の中に使うエンコーディング（`Shift_JIS` の「表」は 95 5C，GBK の「乗」は 81 5C）の本文も，言語に依らず VS Code が保存するのと同じバイト列を其の儘渡し，CLI がディスク上のファイルと同じ入力を読む（整形仕様 3.2，5.1）
		// 不透明なバイトを含む入力の出力は入力と同じエンコーディングの為，出力をドキュメントのエンコーディングで読む
		for(const LanguageId of ["javascript", "c"]) for(const [Encoding, Char] of [["shiftjis", "\u8868"], ["gbk", "\u4E57"]]) {
			Text = `f( "${Char}" ,  1);\n`;
			Doc.languageId = LanguageId;
			Doc.encoding = Encoding;
			const Before = Widths.length, Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			await Settle();
			Assert.equal(Widths.length, Before + 1, `${LanguageId} ${Encoding}: the document was not sent to the formatter`);
			Assert(LastInput.equals(Codecs.get(Encoding).Encode(Text)), `${LanguageId} ${Encoding}: the document was not sent as saved`);
			const Expected = `f("${Char}", 1);\n`;
			Complete({ Kind: "completed", Code: 0, Stdout: Codecs.get(Encoding).Encode(Expected), Stderr: "" });
			Assert.equal((await Pending)[0].newText, Expected, `${LanguageId} ${Encoding}`);
			Assert.equal(
				JSON.stringify(CodecCalls.findLast(Call => Call[0] === "decode")),
				JSON.stringify(["decode", { encoding: Encoding }])
			);
			Changed({ document: { ...Doc, version: Doc.version + 1, getText: () => Expected } });
			Assert.equal(Stored.get(Uri.toString()).length, 0);
		}
		// UTF-8 以外のドキュメントの診断は，CLI が列を数えたバイト列の位置を UTF-16 の位置へ換算する（整形仕様 5.1，9.2）
		// 不透明なバイトとして読む C の列は渡した `Shift_JIS` のバイト数で，`return` は `\tif(puts("日本語") && (v = b)) ` の 28 文字の後に在る
		// 宣言で読む Python・Ruby の列はデコードした本文の UTF-8 のバイト数で，`b` は其々 `def f(a: str = "日本語", ` の 22 文字，`def f(a = "日本語", ` の 17 文字の後に在る
		Doc.encoding = "shiftjis";
		for(
			const [LanguageId, Original, Row, Start, End, Message] of [
				[
					"c",
					"int g(int b) {\n\tint v;\n\tif(puts(\"\u65E5\u672C\u8A9E\") && (v = b)) return 1;\n\treturn v;\n}\n",
					7,
					28,
					34,
					"Violation: Add the required comment before this `return`"
				],
				[
					"python",
					"# -*- coding: cp932 -*-\ndef f(a: str = \"\u65E5\u672C\u8A9E\", b = 1) -> None:\n\tpass\n",
					1,
					22,
					23,
					"Review: Add an explicit type to parameter 'b'"
				],
				[
					"ruby",
					"# encoding: cp932\n#\n# @param a\n# @param b\n# @return\ndef f(a = \"\u65E5\u672C\u8A9E\", b = 1)\n\ta + b\nend\n",
					4,
					17,
					18,
					"Violation: Documentation is missing a description for parameter 'b'"
				]
			]
		) {
			Text = Original;
			Doc.languageId = LanguageId;
			const Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			await Settle();
			Complete(await RunFormatter(Binary, LastInput, "columns", LanguageId, 128, Cancellation().Token, Channel));
			const Edits = await Pending;
			// 整形結果を適用した本文への診断の反映
			Text = Edits.length ? Edits[0].newText : Original;
			Doc.lineCount = Text.split("\n").length;
			if(Edits.length) Changed({ document: { ...Doc, version: Doc.version + 1, getText: () => Text } });
			const Located = Stored.get(Uri.toString()).find(Diagnostic => Diagnostic.message === Message);
			Assert(Located, `${LanguageId}: ${Message} was not reported`);
			Assert.equal(
				JSON.stringify([Located.range.start, Located.range.end]),
				JSON.stringify([{ line: Row, character: Start }, { line: Row, character: End }]),
				`${LanguageId}: ${Message}`
			);
		}
		Doc.lineCount = 2;
		Doc.encoding = "utf8";
		Text = "int x;\n";
		Doc.languageId = "c";
		// \u898B\u9001\u306E\u76F4\u5F8C\u306E\u89E3\u6790\u306E\u4ED8\u52A0\u8A3A\u65AD\u306F\uFF0C`; ` \u306E\u524D\u3092\u539F\u56E0\uFF0C\u5F8C\u3092\u5BFE\u51E6\u3068\u3057\u3066\u539F\u56E0\u3092\uFF12\u5EA6\u8FF0\u3079\u306A\u3044
		for(
			const [Notice, Cause, Remedy] of [
				[
					"input syntax error; correct the input syntax before retrying",
					"input syntax error",
					"Correct the input syntax before retrying."
				],
				["parser recognition failed; verify the source syntax", "parser recognition failed", "Verify the source syntax."],
				["syntax error; retry", "parser could not read the source", "Syntax error; retry."]
			]
		) {
			Text = "int  count;\n";
			const Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			Complete(
				{
					Kind: "completed",
					Code: 0,
					Stdout: Buffer.from(Text),
					Stderr: `[skip] <stdin>:1:6: parser could not read the source\n[notice] <stdin>:1:6: ${Notice}\n`
				}
			);
			Assert.equal((await Pending).length, 0);
			const Diagnostic = Stored.get(Uri.toString())[0];
			Assert.equal(Diagnostic.message, `Formatting was skipped: ${Cause}.`);
			VerifyRemedy(Doc, Diagnostic, Remedy);
			Assert(Notifications.at(-1).Msg.endsWith(`: Formatting was skipped: ${Cause}. ${Remedy}`));
			Assert.equal(Notifications.at(-1).Msg.split(Cause).length, 2);
		}
		// BOM 付のドキュメントの本文の U+FEFF を保持出来ない理由の記号も，固定理由として通知する
		Text = "\uFEFF<p>alpha</p>\n";
		Doc.languageId = "html";
		Doc.encoding = "utf8bom";
		const Leading = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
		await Settle();
		Assert.equal(LastInput.toString("utf8"), "\uFEFF\uFEFF<p>alpha</p>\n");
		Complete(
			{
				Kind: "completed",
				Code: 0,
				Stdout: Buffer.from("\uFEFF\uFEFF<p>alpha</p>\n"),
				Stderr: "[skip] <stdin>: leading U+FEFF text cannot be preserved without a BOM\n"
			}
		);
		Assert.equal((await Leading).length, 0);
		Assert(Notifications.at(-1).Msg.endsWith(": Formatting was skipped: leading U+FEFF text cannot be preserved without a BOM."));
		// 通常の空白として読める言語では，検証済の BOM 無の結果を適用する
		Text = "\uFEFFlet count = 1;\n";
		Doc.languageId = "javascript";
		const Spaced = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
		await Settle();
		Assert.equal(LastInput.toString("utf8"), "\uFEFF\uFEFFlet count = 1;\n");
		Complete({ Kind: "completed", Code: 0, Stdout: Buffer.from("let count = 1;\n"), Stderr: "" });
		Assert.equal((await Spaced)[0].newText, "let count = 1;\n");
		Changed({ document: { ...Doc, version: Doc.version + 1, getText: () => "let count = 1;\n" } });
		Doc.encoding = "utf8";
		Text = "int x;\n";
		Doc.languageId = "c";
		// バージョン又は本文の変更及び正常完了の個別照合
		// バージョンと本文の変更状態を累積してから変更無を確かめる為に此の順を保つ
		for(const Change of ["version", "text", "none"]) {
			Stored.set(Uri.toString(), [{ message: "old diagnostic" }]);
			const Original = Text, Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			if(Change === "version") ++Doc.version;
			if(Change === "text") Text = "int y;\n";
			Complete({ Kind: "completed", Code: 0, Stdout: Buffer.from(Original), Stderr: "" });
			Assert.equal((await Pending).length, 0);
			if(Change === "none") Assert.equal(Stored.get(Uri.toString()).length, 0);
			else Assert.equal(Stored.has(Uri.toString()), false, `stale diagnostics after ${Change} change`);
		}
		Selection = "Don't Show Again";
		// CRLF のドキュメントは整形結果の LF の本文と改行様式の切替を返し，CRLF へ戻さない
		Stored.set(Uri.toString(), [{ message: "old diagnostic" }]);
		Text = "int  x;\r\n";
		Doc.eol = 2;
		const Version = Doc.version, Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
		Complete({ Kind: "completed", Code: 0, Stdout: Buffer.from("int x;\n"), Stderr: "" });
		const Edits = await Pending;
		Assert.equal(Edits.length, 2);
		Assert.equal(Edits[0].newText, "int x;\n");
		Assert.equal(Edits[1].newEol, 1);
		// 改行様式だけを切り替えた途中のバージョンでは診断を消さず，本文の置換後に更新する
		Changed({ document: { ...Doc, version: Version + 1, getText: () => "int  x;\n" } });
		Assert.equal(Stored.get(Uri.toString()).length, 1);
		Changed({ document: { ...Doc, version: Version + 2, getText: () => "int x;\n" } });
		Assert.equal(Stored.get(Uri.toString()).length, 0);
		Assert.equal(Notifications.filter(Item => Item.Msg.includes("Line endings changed from CRLF to LF")).length, 1);
		await new Promise(Resolve => setImmediate(Resolve));
		Assert.equal(Preferences.get("notifyLineEndingChanges"), false);
		Assert.equal(Notifications.at(-1).Items.at(-1), "Don't Show Again");
		Selection = "Change End of Line Sequence";
		// 混在する改行と単独の CR は VS Code が逐語内容を保てない為，原文と診断の状態を検査する
		for(const Formatted of ["const char *s = R\"(a\r\nb)\";\n", "const char *s = R\"(a\rb)\";\n"]) {
			Text = "const char *s=R\"(a\r\nb)\";\r\n";
			Doc.eol = 2;
			Stored.set(Uri.toString(), [{ message: "old diagnostic" }]);
			const Original = Text, NoticeAt = Notices.length, Watcher = Changed;
			const Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			Complete({ Kind: "completed", Code: 0, Stdout: Buffer.from(Formatted), Stderr: "" });
			Assert.equal((await Pending).length, 0, "unrepresentable line endings were applied");
			Assert.equal(Text, Original);
			Assert.equal(Doc.eol, 2);
			Assert.equal(Stored.get(Uri.toString())[0].severity, 1);
			Assert.equal(
				Stored.get(Uri.toString())[0].message,
				Formatted.includes("a\rb") ?
				"Formatting was not applied: VS Code cannot preserve lone CR inside literals." :
				"Formatting was not applied: preserving CR in multiline literals would mix LF and CRLF."
			);
			VerifyRemedy(
				Doc,
				Stored.get(Uri.toString())[0],
				"Change the document to LF and retry; this also changes CR characters inside literals."
			);
			Assert.equal(Changed, Watcher, "rejected output installed a diagnostic watcher");
			Assert(Notices.slice(NoticeAt).some(Msg => Msg.includes("CR characters inside literals")));
		}
		await Promise.resolve();
		const Mixed = Notifications.filter(Item => Item.Msg.includes("preserving CR in multiline literals"));
		Assert.equal(Mixed.length, 1);
		Assert(Mixed[0].Msg.includes("CR characters inside literals"));
		Assert(!Mixed[0].Items.includes("Don't Show Again"));
		Assert(Commands.some(Args => Args[0] === "workbench.action.editor.changeEOL"));
		Selection = undefined;
		// 設定で通知を無効にした後の LF への切替は通知しない
		Text = "int  x;\r\n";
		Doc.eol = 2;
		const Again = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
		Complete({ Kind: "completed", Code: 0, Stdout: Buffer.from("int x;\n"), Stderr: "" });
		await Again;
		Changed({ document: { ...Doc, version: Doc.version + 2, getText: () => "int x;\n" } });
		Assert.equal(Notifications.filter(Item => Item.Msg.includes("Line endings changed from CRLF to LF")).length, 1);
		// 単一様式の CRLF と改行無の本文は，其の儘表せる様式で編集する
		for(const [Eol, Formatted, ExpectedEol] of [[1, "a\r\nb\r\n", 2], [2, "a\r\nb\r\n", 2], [2, "value", 2]]) {
			Text = "unformatted\n";
			Doc.eol = Eol;
			const Version = Doc.version, Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			Complete({ Kind: "completed", Code: 0, Stdout: Buffer.from(Formatted), Stderr: "" });
			const Edits = await Pending;
			Assert.equal(Edits[0].newText, Formatted);
			Assert.equal(Edits.length, Eol == ExpectedEol ? 1 : 2);
			if(Eol != ExpectedEol) Assert.equal(Edits[1].newEol, ExpectedEol);
			Changed({ document: { ...Doc, version: Version + (Eol == ExpectedEol ? 1 : 2), getText: () => Formatted } });
			Assert.equal(Stored.get(Uri.toString()).length, 0);
		}
		// 拡張子で確定した読みを CLI へ渡し，BOM 付のドキュメントの BOM の告知を問題にせず出力パネルへ書く
		Text = "const x = \"\u00E9\";\n";
		Doc.eol = 1;
		Doc.encoding = "utf8bom";
		const LanguageAt = LangArgs.length, BomNoticeAt = Notices.filter(Msg => Msg.includes("UTF-8 BOM")).length;
		for(const Ext of ["cjs", "mjs"]) {
			Doc.fileName = "/source." + Ext;
			Doc.languageId = "javascript";
			const Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			Complete(
				{
					Kind: "completed",
					Code: 0,
					Signal: null,
					Stdout: Buffer.from(Text),
					Stderr: "[notice] <stdin>: Input has a UTF-8 BOM; successful output omits it\n"
				}
			);
			Assert.equal((await Pending).length, 0);
			Assert.equal(Stored.get(Uri.toString()).length, 0, "normalization notice became a Problem");
		}
		Assert.deepEqual(LangArgs.slice(LanguageAt), ["cjs", "mjs"]);
		Assert.equal(Notices.filter(Msg => Msg.includes("UTF-8 BOM")).length, BomNoticeAt + 2);
		Doc.encoding = "utf8";
		// `.h` のドキュメントは VS Code の言語の ID を其の儘渡す（整形仕様 3.2，11.1）
		const HeaderAt = LangArgs.length;
		for(const LanguageId of ["cpp", "c"]) {
			Doc.fileName = "/source.h";
			Doc.languageId = LanguageId;
			const Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			Complete({ Kind: "completed", Code: 0, Signal: null, Stdout: Buffer.from(Text), Stderr: "" });
			Assert.equal((await Pending).length, 0);
		}
		Assert.deepEqual(LangArgs.slice(HeaderAt), ["cpp", "c"]);
		// VS Code が HTML に関連付けるテンプレートのドキュメントは，CLI の名指のファイルと同じ言語・結果で整形する（整形仕様 3.2，5.1）
		Text = "<div   class=\"a\">x</div>\n<% if (a) { %>\n<p   >y</p>\n<% } %>\n";
		const TemplateExpected = "<div class=\"a\">x</div>\n<% if (a) { %>\n<p>y</p>\n<% } %>\n";
		const TemplateDir = FileSystem.mkdtempSync(Path.join(FileSystem.realpathSync(Os.tmpdir()), "shavefmt-template-"));
		const TemplatePath = Path.join(TemplateDir, "source.jsp");
		FileSystem.writeFileSync(TemplatePath, Text);
		Assert.equal(ChildProcess.spawnSync(Binary, ["--write", "--no-lint", TemplatePath]).status, 0);
		Assert.equal(FileSystem.readFileSync(TemplatePath, "utf8"), TemplateExpected);
		FileSystem.rmSync(TemplateDir, { recursive: true });
		Doc.fileName = "/source.jsp";
		Doc.languageId = "html";
		const Template = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
		await Settle();
		Assert.equal(LangArgs.at(-1), "html");
		Complete(await RunFormatter(Binary, LastInput, "template", "html", 128, Cancellation().Token, Channel));
		Assert.equal((await Template)[0].newText, TemplateExpected);
		Changed({ document: { ...Doc, version: Doc.version + 1, getText: () => TemplateExpected } });
		Text = "const x = \"\u00E9\";\n";
		Doc.fileName = "/source.mjs";
		Doc.languageId = "javascript";
		// 完全な固定本文の行だけを問題として扱い，終端を失った警告は受理しない
		const Warning = "[warn] <stdin>:1:1: Violation: Replace `NULL` with `nullptr`";
		for(const Stderr of [Warning, Warning + "\n" + Warning]) {
			const Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			Complete({ Kind: "completed", Code: 0, Signal: null, Stdout: Buffer.from(Text), Stderr });
			Assert.equal((await Pending).length, 0);
			Assert.equal(Stored.get(Uri.toString()).length, Stderr.includes("\n") ? 1 : 0);
		}
		// 通知・診断・失敗理由の表示は安全化し，整形本文を保持
		{
			const Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			Complete(
				{
					Kind: "completed",
					Code: 0,
					Signal: null,
					Stdout: Buffer.from(Text),
					Stderr: "[notice] 日本語\u202E\n[warn] <stdin>:1:1: Review: 日本語\x1B\u200B\n"
				}
			);
			Assert.equal((await Pending).length, 0);
			Assert.equal(Stored.get(Uri.toString())[0].message, "Review: 日本語??");
			Assert.ok(Notices.some(Msg => Msg.endsWith("[notice] 日本語?")));
			const Failed = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			Complete({ Kind: "completed", Code: 1, Signal: null, Stdout: Buffer.alloc(0), Stderr: "日本語\n\x1B\u200B" });
			Assert.equal((await Failed).length, 0);
			Assert.ok(Notices.some(Msg => Msg.endsWith("shavefmt exited with code 1: 日本語")));
			Assert.ok(Notices.some(Msg => Msg.endsWith(": ??")));
		}
		// UTF-8 の位置を UTF-16 の語又は１文字へ換算し，見送と助言は情報として示す
		Text = "日本語 + 😀 tail\n";
		const Report = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
		Complete(
			{
				Kind: "completed",
				Code: 0,
				Stdout: Buffer.from(Text),
				Stderr: "[notice] <stdin>:1:11: input syntax error; correct the input syntax before retrying\n" +
				"[warn] <stdin>:1:1: Review: first\n[warn] <stdin>:1:11: Violation: second\n" + "[warn] <stdin>:1:11: Second finding\n" +
				"[skip] <stdin>:1:13: unsupported construct\n[notice] <stdin>: format smaller independently valid inputs\n" +
				"[notice] <stdin>:1:13: parser recognition failed; verify the source syntax\n" + "[notice] <stdin>:1:18: standalone remedy\n"
			}
		);
		Assert.equal((await Report).length, 0);
		const Records = Stored.get(Uri.toString());
		Assert.equal(Records.length, 5);
		Assert.deepEqual(
			Array.from(Records, Item => [Item.severity, Item.range.start.character, Item.range.end.character]),
			[[2, 0, 3], [1, 4, 5], [1, 4, 5], [2, 6, 8], [2, 9, 13]]
		);
		Assert.equal(Records[1].message, "Violation: second");
		Assert.equal(Records[2].message, "Second finding");
		Assert.strictEqual(Records[1].relatedInformation, Records[2].relatedInformation);
		Assert.equal(Records[3].message, "Formatting was skipped: unsupported construct.");
		Assert.equal(Records[4].message, "Standalone remedy.");
		for(const Idx of [1, 3]) {
			const Related = Records[Idx].relatedInformation;
			Assert.equal(Related.length, Idx == 3 ? 2 : 1);
			for(const Notice of Related) {
				Assert.strictEqual(Notice.location.uri, Uri);
				Assert.strictEqual(Notice.location.range, Records[Idx].range);
			}
		}
		Assert.equal(Records[1].relatedInformation[0].message, "Input syntax error; correct the input syntax before retrying.");
		Assert.equal(Records[3].relatedInformation[1].message, "Parser recognition failed; verify the source syntax.");
		Assert.equal(Records[3].relatedInformation[0].message, "Format smaller independently valid inputs.");
		Assert(
			Notifications.at(-1).Msg.endsWith("Formatting was skipped: unsupported construct. Format smaller independently valid inputs.")
		);
		Assert(!Notifications.at(-1).Msg.includes("parser recognition failed"));
		Assert.deepEqual(Notifications.at(-1).Items, ["Show Problems", "Show Output"]);
		Selection = "Show Problems";
		const LocatedSkip = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
		Complete(
			{ Kind: "completed", Code: 0, Stdout: Buffer.from(Text), Stderr: "[skip] <stdin>:1:1: parser could not read the source\n" }
		);
		await LocatedSkip;
		await Promise.resolve();
		Assert.equal(Commands.at(-1)[0], "workbench.actions.view.problems");
		Selection = undefined;
		Assert(Notices.some(Msg => Msg.endsWith("[notice] <stdin>: format smaller independently valid inputs")));
		const Unlocated = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
		Complete(
			{
				Kind: "completed",
				Code: 0,
				Stdout: Buffer.from(Text),
				Stderr:
				"[skip] <stdin>: parsing exceeds the time limit\n[warn] <stdin>: invalid warning\n" + "[warn] <stdin>:1:1: Positioned warning\n"
			}
		);
		await Unlocated;
		const UnlocatedRecords = Stored.get(Uri.toString());
		Assert.equal(UnlocatedRecords.length, 2);
		Assert.equal(UnlocatedRecords[0].range.start.character, 0);
		Assert.equal(UnlocatedRecords[0].range.end.character, "日本語 + 😀 tail".length);
		Assert.equal(UnlocatedRecords[0].severity, 2);
		Assert.equal(UnlocatedRecords[0].message, "Formatting was skipped: parsing exceeds the time limit.");
		Assert.equal(UnlocatedRecords[0].relatedInformation, undefined);
		Assert.equal(UnlocatedRecords[1].relatedInformation, undefined);
		Assert(Notifications.at(-1).Msg.endsWith("Formatting was skipped: parsing exceeds the time limit."));
		Assert.deepEqual(Notifications.at(-1).Items, ["Show Output"]);
		// 最初の見送に位置が無くても，後続の位置付の見送を Problems へ案内する
		const MixedSkip = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
		Complete(
			{
				Kind: "completed",
				Code: 0,
				Stdout: Buffer.from(Text),
				Stderr: "[skip] <stdin>: first unlocated\n[skip] <stdin>:1:1: located later\n"
			}
		);
		await MixedSkip;
		Assert.deepEqual(Notifications.at(-1).Items, ["Show Problems", "Show Output"]);
		// 対処は直後且つ同じ対象だけを通知に添え，別位置・別ファイル・後続の告知を混ぜない
		for(
			const Notice of [
				"[notice] <stdin>:1:11: different position\n",
				"[notice] other.c:1:13: other file\n",
				"\n[notice] <stdin>: delayed notice\n",
				"unmatched line\n[notice] <stdin>: delayed notice\n",
				"[notice] <stdin>: first remedy\n[notice] <stdin>: second notice\n"
			]
		) {
			const Success = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			Complete({ Kind: "completed", Code: 0, Stdout: Buffer.from(Text), Stderr: "" });
			await Success;
			const Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			Complete(
				{ Kind: "completed", Code: 0, Stdout: Buffer.from(Text), Stderr: "[skip] <stdin>:1:13: unsupported construct\n" + Notice }
			);
			await Pending;
			const Skipped = Stored.get(Uri.toString()).find(Item => Item.message === "Formatting was skipped: unsupported construct.");
			Assert.equal(Skipped.relatedInformation?.[0]?.message, Notice.includes("first remedy") ? "First remedy." : undefined);
			Assert(
				Notifications.at(-1).Msg.endsWith(
					"Formatting was skipped: unsupported construct." + (Notice.includes("first remedy") ? " First remedy." : "")
				)
			);
		}
		// 対処も上限の件数へ含め，保存を打ち切った後も照合した総数を数える
		const LimitedDiagnostics = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
		Complete(
			{
				Kind: "completed",
				Code: 0,
				Stdout: Buffer.from(Text),
				Stderr: "[skip] <stdin>:1:1: diagnostic limit\n[notice] <stdin>: first remedy\n" +
				"[warn] <stdin>:1:1: Review: same position\n".repeat(999)
			}
		);
		await LimitedDiagnostics;
		Assert.equal(Stored.get(Uri.toString()).length, 999);
		Assert(Notices.some(Line => Line.endsWith("diagnostics truncated at 1000 of 1001")));
		// 見送はドキュメントと理由の組で管理し，成功後は同じ理由も知らせる
		const SkippedAt = Notifications.length;
		for(const Reason of ["parser could not read the source", "parser could not read the source", "input exceeds size limit"]) {
			const Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			Complete({ Kind: "completed", Code: 0, Stdout: Buffer.from(Text), Stderr: `[skip] <stdin>: ${Reason}\n` });
			await Pending;
			Assert.equal(Stored.get(Uri.toString())[0].message, `Formatting was skipped: ${Reason}.`);
		}
		Assert.equal(Notifications.length, SkippedAt + 2);
		const RecoveredSkip = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
		Complete({ Kind: "completed", Code: 0, Stdout: Buffer.from(Text), Stderr: "" });
		await RecoveredSkip;
		const RepeatedSkip = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
		Complete(
			{ Kind: "completed", Code: 0, Stdout: Buffer.from(Text), Stderr: "[skip] <stdin>: parser could not read the source\n" }
		);
		await RepeatedSkip;
		Assert.equal(Notifications.length, SkippedAt + 3);
		// 固定の失敗理由だけを通知し，同じ理由の繰返は１度だけ知らせる
		Selection = "Report Issue";
		{
			const Before = Notifications.length, Existing = [{ message: "existing violation", severity: 1 }];
			Stored.set(Uri.toString(), Existing);
			// 安全な文字だけの固定の理由は原因へ括弧で添え，其れ以外の文字を含む理由・パス付の行は添えない
			for(
				const [Detail, Cause] of [
					[
						"a directive comment has no placement that keeps its contract",
						"formatter defect (a directive comment has no placement that keeps its contract)"
					],
					[
						"a directive comment has no placement that keeps its contract",
						"formatter defect (a directive comment has no placement that keeps its contract)"
					],
					["a synthetic group has no parser wrapper", "formatter defect (a synthetic group has no parser wrapper)"],
					["detail in folder/日本語.c", "formatter defect"],
					["detail: <private source>", "formatter defect"]
				]
			) {
				const Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
				Complete(
					{ Kind: "completed", Code: 1, Stdout: Buffer.alloc(0), Stderr: `Error: formatter defect, left unchanged: <stdin>: ${Detail}\n` }
				);
				Assert.equal((await Pending).length, 0);
				Assert.equal(Stored.get(Uri.toString())[0].message, `Formatting was not applied: ${Cause}.`);
				VerifyRemedy(Doc, Stored.get(Uri.toString())[0], "Report the issue with the formatter version.");
				Assert(Notifications.at(-1).Msg.endsWith(`Formatting was not applied: ${Cause}. Report the issue with the formatter version.`));
			}
			for(const Label of ["folder/source.c", "<stdin>:1:1"]) {
				const Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
				Complete(
					{
						Kind: "completed",
						Code: 1,
						Stdout: Buffer.alloc(0),
						Stderr: `Error: formatter defect, left unchanged: ${Label}: a synthetic group has no expression\n`
					}
				);
				Assert.equal((await Pending).length, 0);
				Assert.equal(Stored.get(Uri.toString())[0].message, "Formatting was not applied: formatter defect.");
			}
			Assert.equal(Notifications.length, Before + 3);
			Assert(Notifications.at(-1).Items.includes("Report Issue"));
		}
		await Promise.resolve();
		const Reports = Commands.filter(Args => Args[0] === "workbench.action.openIssueReporter");
		Assert(Reports.length);
		for(const Args of Reports) {
			Assert.equal(Args.length, 2);
			Assert.equal(Args[1].extensionId, "foogoo.shavefmt");
			Assert(Args[1].issueTitle.startsWith("Formatting was not applied: formatter defect"));
			Assert(!/Report|Install|retry|folder|日本語|private|source|<|:.*:/.test(Args[1].issueTitle));
			Assert.deepEqual(Object.keys(Args[1]).sort(), ["extensionId", "issueTitle"]);
		}
		Selection = undefined;
		// 成功後の再発は改めて通知し，未知の本文と不具合の固定理由を区別する
		for(
			const [Stderr, Cause, Remedy, IsReportable] of [
				[
					"Error: formatter defect, left unchanged: <stdin>: internal detail\n",
					"formatter defect (internal detail)",
					"Report the issue with the formatter version.",
					true
				],
				["Error: unknown failure\n", "formatter process failed", "See Output for details.", false],
				[
					"Error: formatting could not be completed (parser initialization failed)\n",
					"parser initialization failed",
					`Install the ${process.platform}-${process.arch} package of Shave Format again.`,
					true
				],
				[
					"Error: formatting could not be completed (out of memory or execution resources EXTRA)\n",
					"formatter process failed",
					"See Output for details.",
					false
				]
			]
		) {
			const Success = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			Complete({ Kind: "completed", Code: 0, Stdout: Buffer.from(Text), Stderr: "" });
			await Success;
			Assert.equal(Stored.get(Uri.toString()).length, 0);
			const Before = Notifications.length, Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			Complete({ Kind: "completed", Code: 1, Stdout: Buffer.alloc(0), Stderr });
			await Pending;
			Assert.equal(Notifications.length, Before + 1);
			Assert.equal(Stored.get(Uri.toString())[0].message, `Formatting was not applied: ${Cause}.`);
			VerifyRemedy(Doc, Stored.get(Uri.toString())[0], Remedy);
			Assert(Notifications.at(-1).Msg.endsWith(`Formatting was not applied: ${Cause}. ${Remedy}`));
			Assert.equal(Notifications.at(-1).Items.includes("Report Issue"), IsReportable);
			Assert.equal(Notifications.at(-1).Level, Stderr.includes("parser initialization failed") ? "error" : "warning");
			Assert.equal(Stored.get(Uri.toString())[0].severity, Stderr.includes("parser initialization failed") ? 0 : 1);
			// 診断を残す失敗は，同じ原因でも別のドキュメントを個別に通知する
			if(Stderr === "Error: unknown failure\n") {
				const OtherFailure = { ...Doc, uri: { toString: () => "untitled:failure-other.c" } };
				const Pending = Provider.provideDocumentFormattingEdits(OtherFailure, {}, Cancellation().Token);
				Complete({ Kind: "completed", Code: 1, Stdout: Buffer.alloc(0), Stderr });
				Assert.equal((await Pending).length, 0);
				Assert.equal(Notifications.length, Before + 2);
				Assert.equal(Stored.get(OtherFailure.uri.toString())[0].message, "Formatting was not applied: formatter process failed.");
				VerifyRemedy(OtherFailure, Stored.get(OtherFailure.uri.toString())[0], "See Output for details.");
			}
		}
		// 信号の名前や子の詳細を通知・報告の本文へ混ぜない
		Selection = "Report Issue";
		const CrashLogAt = Notices.length, Crashed = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
		Complete({ Kind: "completed", Code: null, Signal: "SIGSEGV", Stdout: Buffer.alloc(0), Stderr: "private source detail" });
		await Crashed;
		await Promise.resolve();
		Assert.equal(
			Notifications.at(-1).Msg,
			"Shave Format: folder/日本語?.c: Formatting was not applied: formatter crashed. Report the issue with the formatter version."
		);
		Assert.equal(Commands.at(-1)[1].extensionId, "foogoo.shavefmt");
		Assert.equal(Commands.at(-1)[1].issueTitle, "Formatting was not applied: formatter crashed.");
		Assert.equal(Stored.get(Uri.toString())[0].message, "Formatting was not applied: formatter crashed.");
		VerifyRemedy(Doc, Stored.get(Uri.toString())[0], "Report the issue with the formatter version.");
		Assert.deepEqual(Object.keys(Commands.at(-1)[1]).sort(), ["extensionId", "issueTitle"]);
		Assert(Notices.slice(CrashLogAt).some(Line => Line.endsWith("shavefmt terminated by signal SIGSEGV: private source detail")));
		Assert(!Notices.slice(CrashLogAt).some(Line => Line.includes("exited with code null")));
		Selection = undefined;
		// 詳細の無いシグナルと，数値の終了コードの記録も別々に保つ
		for(
			const [Code, Signal, Stderr, Expected] of [
				[null, "SIGTERM", "", "shavefmt terminated by signal SIGTERM"],
				[3, null, "failure detail", "shavefmt exited with code 3: failure detail"]
			]
		) {
			const LogAt = Notices.length, Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			Complete({ Kind: "completed", Code, Signal, Stdout: Buffer.alloc(0), Stderr });
			await Pending;
			Assert(Notices.slice(LogAt).some(Line => Line.endsWith(Expected)));
			Assert(!Notices.slice(LogAt).some(Line => Line.includes("exited with code null")));
		}
		for(
			const [Kind, Reason, Remedy] of [
				["busy", "too many formatting requests are queued (16 MiB total)", "Format again after current requests finish."],
				["overflow", "formatter returned more output than its limit", "Report the issue with the formatter version."],
				["spawnError", "could not start", `Install the ${process.platform}-${process.arch} package of Shave Format again.`]
			]
		) {
			const Before = Notifications.length, LogAt = Notices.length, Existing = [{ message: "existing violation", severity: 1 }];
			Stored.set(Uri.toString(), Existing);
			for(let Repeat = 0; Repeat < 2; ++Repeat) {
				const Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
				Complete({ Kind });
				Assert.equal((await Pending).length, 0);
			}
			Assert.equal(Notifications.length, Before + 1);
			Assert(Notifications.at(-1).Msg.includes(Reason));
			Assert(Notifications.at(-1).Msg.includes(Remedy));
			Assert.equal(Notifications.at(-1).Level, Kind === "spawnError" ? "error" : "warning");
			Assert.equal(Notifications.at(-1).Items.includes("Report Issue"), Kind === "overflow");
			if(Kind === "overflow") {
				Assert.equal(Stored.get(Uri.toString())[0].severity, 1);
				VerifyRemedy(Doc, Stored.get(Uri.toString())[0], Remedy);
			} else Assert.strictEqual(Stored.get(Uri.toString()), Existing);
			if(Kind === "busy") {
				Assert.equal(Notices.slice(LogAt).filter(Line => Line.includes("too many formatting requests are queued")).length, 2);
			}
			// 通知だけの起動失敗もドキュメント毎に知らせ，診断は作らない
			if(Kind === "spawnError") {
				const OtherFailure = { ...Doc, uri: { toString: () => "untitled:failure-other.c" } };
				const OtherExisting = Stored.get(OtherFailure.uri.toString());
				const Pending = Provider.provideDocumentFormattingEdits(OtherFailure, {}, Cancellation().Token);
				Complete({ Kind });
				Assert.equal((await Pending).length, 0);
				Assert.equal(Notifications.length, Before + 2);
				Assert.equal(Notifications.at(-1).Level, "error");
				Assert.strictEqual(Stored.get(OtherFailure.uri.toString()), OtherExisting);
			}
		}
		// リソース不足の起動失敗は入直の Error と区別し，既存診断を保持する
		for(const ErrorCode of ["EAGAIN", "EMFILE", "ENFILE", "ENOMEM"]) {
			const Success = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			Complete({ Kind: "completed", Code: 0, Stdout: Buffer.from(Text), Stderr: "" });
			await Success;
			const Existing = [{ message: "existing violation", severity: 1 }], Before = Notifications.length;
			Stored.set(Uri.toString(), Existing);
			for(let Repeat = 0; Repeat < 2; ++Repeat) {
				const Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
				Complete({ Kind: "spawnError", ErrorCode });
				Assert.equal((await Pending).length, 0);
			}
			Assert.equal(Notifications.length, Before + 1);
			Assert.equal(Notifications.at(-1).Level, "warning");
			Assert(
				Notifications.at(-1).Msg.endsWith(
					"Formatting was not applied: out of memory or execution resources." +
					" Retry after releasing memory or execution resources; report persistent failures with the formatter version."
				)
			);
			Assert(!Notifications.at(-1).Msg.includes("Install"));
			Assert(Notifications.at(-1).Items.includes("Report Issue"));
			Assert.strictEqual(Stored.get(Uri.toString()), Existing);
		}
		// 導入の不備と未分類の起動失敗は，必要なパッケージを Error で案内する
		for(const ErrorCode of ["EACCES", "ENOENT", "ENOEXEC", undefined]) {
			const Success = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			Complete({ Kind: "completed", Code: 0, Stdout: Buffer.from(Text), Stderr: "" });
			await Success;
			const Existing = [{ message: "existing violation", severity: 1 }];
			Stored.set(Uri.toString(), Existing);
			const Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			Complete({ Kind: "spawnError", ErrorCode });
			await Pending;
			Assert.equal(Notifications.at(-1).Level, "error");
			Assert(
				Notifications.at(-1).Msg.endsWith(
					`Formatting was not applied: formatter could not start. Install the ${process.platform}-${
						process.arch
					} package of Shave Format again.`
				)
			);
			Assert.strictEqual(Stored.get(Uri.toString()), Existing);
		}
		// 拡張機能自身の入力上限も，原因だけの先頭行診断と対処付の通知を返す
		const Oversized = {
			...Doc,
			uri: { toString: () => "untitled:oversized.c" },
			getText: () => "x".repeat(MaxInputBytes + 1),
			lineAt: () => ({ text: "x" })
		};
		const WidthAt = Widths.length;
		Assert.equal((await Provider.provideDocumentFormattingEdits(Oversized, {}, Cancellation().Token)).length, 0);
		Assert.equal(Widths.length, WidthAt);
		const SizeDiagnostic = Stored.get(Oversized.uri.toString())[0];
		Assert.equal(SizeDiagnostic.message, "Formatting was skipped: input exceeds size limit.");
		Assert.equal(SizeDiagnostic.severity, 2);
		Assert.equal(SizeDiagnostic.range.start.character, 0);
		Assert.equal(SizeDiagnostic.range.end.character, 1);
		VerifyRemedy(Oversized, SizeDiagnostic, "Provide independently valid input within 16 MiB.");
		Assert(
			Notifications.at(-1).Msg.endsWith(
				"Formatting was skipped: input exceeds size limit. Provide independently valid input within 16 MiB."
			)
		);
		// 上限は子プロセスが受け取る保存時と同じバイト列で判定し，BOM 付のドキュメントは BOM を含めて数える
		for(
			const [Encoding, Body, IsSent] of [
				["utf8", "x".repeat(MaxInputBytes), true],
				["utf8", "\u00E9" + "x".repeat(MaxInputBytes - 2), true],
				["utf8", "\u00E9" + "x".repeat(MaxInputBytes - 1), false],
				["utf8bom", "\u00E9" + "x".repeat(MaxInputBytes - 5), true],
				["utf8bom", "x".repeat(MaxInputBytes - 2), false]
			]
		) {
			const Bounded = { ...Oversized, uri: { toString: () => "untitled:bounded.c" }, encoding: Encoding, getText: () => Body };
			const Before = Widths.length, Pending = Provider.provideDocumentFormattingEdits(Bounded, {}, Cancellation().Token);
			await Settle();
			Assert.equal(Widths.length, Before + Number(IsSent));
			if(IsSent) {
				Assert.equal(LastInput.length, MaxInputBytes);
				Complete({ Kind: "cancelled" });
			} else Assert.equal(Stored.get(Bounded.uri.toString())[0].message, "Formatting was skipped: input exceeds size limit.");
			Assert.equal((await Pending).length, 0);
		}
		// 成功迄は別ドキュメントの待機上限も１度だけ通知し，成功後は再通知する
		const Other = { ...Doc, uri: { toString: () => "untitled:other.c" } }, BusyAt = Notifications.length;
		const Busy = Provider.provideDocumentFormattingEdits(Other, {}, Cancellation().Token);
		Complete({ Kind: "busy" });
		await Busy;
		Assert.equal(Notifications.length, BusyAt + 1);
		Assert.equal(Stored.has(Other.uri.toString()), false);
		for(const Recovery of ["unchanged", "changed"]) {
			const Before = Notifications.length;
			for(
				const Result of [
					{ Kind: "cancelled" },
					{ Kind: "completed", Code: 0, Stdout: Buffer.from(Text), Stderr: "[skip] <stdin>: unsupported encoding\n" },
					{ Kind: "completed", Code: 1, Stdout: Buffer.alloc(0), Stderr: "failure detail" }
				]
			) {
				const Pending = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
				Complete(Result);
				await Pending;
				const NoticeAt = Notifications.length, Repeated = Provider.provideDocumentFormattingEdits(Other, {}, Cancellation().Token);
				Complete({ Kind: "busy" });
				await Repeated;
				Assert.equal(Notifications.length, NoticeAt);
			}
			Assert(Notifications.length > Before);
			const Success = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			const Output = Recovery === "unchanged" ? Text : "int count;\n";
			Complete({ Kind: "completed", Code: 0, Stdout: Buffer.from(Output), Stderr: "" });
			const Edits = await Success;
			if(Recovery === "changed") {
				Assert.equal(Edits[0].newText, Output);
				Changed({ document: { ...Doc, version: Doc.version + 1, getText: () => Output } });
			}
			const NoticeAt = Notifications.length;
			for(let Repeat = 0; Repeat < 2; ++Repeat) {
				const Pending = Provider.provideDocumentFormattingEdits(Other, {}, Cancellation().Token);
				Complete({ Kind: "busy" });
				await Pending;
			}
			Assert.equal(Notifications.length, NoticeAt + 1);
		}
		Assert(Notifications.every(Item => !/[\x00-\x1F\x7F\u202E]/u.test(Item.Msg)));
		Assert(Notifications.some(Item => Item.Msg.startsWith("Shave Format: folder/日本語?.c: Formatting was skipped:")));
		Assert(Notifications.some(Item => Item.Msg.startsWith("Shave Format: folder/日本語?.c: Line endings changed")));
		Assert(Notices.some(Line => /^\[[^\]]+\] folder\/日本語\?\.c: process record$/.test(Line)));
		Assert(Notices.every(Line => !/[\x00-\x1F\x7F\u202E]/u.test(Line)));
		// バイナリーが後で無く為った場合も通知し，復旧後は同じプロバイダーで再実行する
		HasBinary = false;
		const MissingAt = Notifications.length;
		for(let Repeat = 0; Repeat < 2; ++Repeat) {
			Assert.equal((await Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token)).length, 0);
		}
		Assert.equal(Notifications.length, MissingAt + 1);
		Assert(Notifications.at(-1).Msg.includes(`${process.platform}-${process.arch}`));
		Closed(Doc);
		await Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
		Assert.equal(Notifications.length, MissingAt + 1);
		HasBinary = true;
		const Recovered = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
		Complete({ Kind: "completed", Code: 0, Stdout: Buffer.from(Text), Stderr: "" });
		Assert.equal((await Recovered).length, 0);
		Assert.equal(Stored.get(Uri.toString()).length, 0);
		// 別のドキュメントでも LF への切替は通知を増やさない
		Text = "int  x;\r\n";
		const OtherLf = { ...Other, eol: 2 }, Formatting = Provider.provideDocumentFormattingEdits(OtherLf, {}, Cancellation().Token);
		Complete({ Kind: "completed", Code: 0, Stdout: Buffer.from("int x;\n"), Stderr: "" });
		await Formatting;
		Changed({ document: { ...OtherLf, version: OtherLf.version + 2, getText: () => "int x;\n" } });
		Assert.equal(Notifications.filter(Item => Item.Msg.includes("Line endings changed from CRLF to LF")).length, 1);
		// 設定を戻すと情報通知が再開し，警告には非表示のボタンを置かない
		Preferences.set("notifyLineEndingChanges", true);
		Text = "int  x;\r\n";
		Doc.eol = 2;
		const Resumed = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
		Complete({ Kind: "completed", Code: 0, Stdout: Buffer.from("int x;\n"), Stderr: "" });
		await Resumed;
		Changed({ document: { ...Doc, version: Doc.version + 2, getText: () => "int x;\n" } });
		Assert.equal(Notifications.filter(Item => Item.Msg.includes("Line endings changed from CRLF to LF")).length, 2);
		Assert(Notifications.filter(Item => Item.Level !== "information").every(Item => !Item.Items.includes("Don't Show Again")));
		Preferences.set("notifyLineEndingChanges", false);
		Selection = undefined;
	} finally {
		// 模擬拡張機能の購読解除
		for(const Subscription of Context.subscriptions) Subscription.dispose();
	}
	// Windows ARM64 でも配布済の x64 を選び，不在でも登録を保持する
	HasBinary = false;
	Provider = undefined;
	Dependencies.process = { platform: "win32", arch: "arm64" };
	const Windows = await LoadTestModule(Filename, Dependencies), WindowsContext = { ...Context, subscriptions: [] };
	Windows.activate(WindowsContext);
	try {
		Assert(Provider);
		Assert(Binaries.at(-1).endsWith("shavefmt-win32-x64.exe"));
		Assert(Notifications.at(-1).Msg.includes("win32-arm64 package of Shave Format"));
		Assert.equal(Notifications.at(-1).Level, "error");
		Assert(!Notifications.at(-1).Msg.includes("win32-x64"));
		const Initial = Notifications.at(-1).Msg, InitialCount = Notifications.length, Previous = Stored.get(Uri.toString());
		Assert(Initial.startsWith("Shave Format: Bundled formatter "));
		Assert(!Initial.includes("Formatting was not applied"));
		await Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
		Assert.equal(Notifications.at(-1).Msg, Initial);
		Assert.equal(Notifications.length, InitialCount);
		Assert.strictEqual(Stored.get(Uri.toString()), Previous);
		// 再起動後も警告は通知し，設定で情報だけを非表示にする
		HasBinary = true;
		const MutedAt = Notifications.length, Muted = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
		Complete({ Kind: "completed", Code: 0, Stdout: Buffer.from("const char *s = R\"(a\r\nb)\";\n"), Stderr: "" });
		await Muted;
		Assert.equal(Notifications.length, MutedAt + 1);
		Assert(!Notifications.at(-1).Items.includes("Don't Show Again"));
		Assert.equal(Stored.get(Uri.toString())[0].severity, 1);
		const Switched = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
		Complete({ Kind: "completed", Code: 0, Stdout: Buffer.from("int x;\n"), Stderr: "" });
		await Switched;
		Changed({ document: { ...Doc, version: Doc.version + 2, getText: () => "int x;\n" } });
		Assert.equal(Notifications.length, MutedAt + 1);
		Assert.equal(Stored.get(Uri.toString()).length, 0);
	} finally {
		for(const Subscription of WindowsContext.subscriptions) Subscription.dispose();
	}
	// 各配布対象の導入失敗には対象名を示し，原因だけを報告する
	for(
		const [Platform, Arch] of [
			["darwin", "arm64"],
			["darwin", "x64"],
			["linux", "arm64"],
			["linux", "x64"],
			["win32", "arm64"],
			["win32", "x64"]
		]
	) {
		HasBinary = false;
		Dependencies.process = { platform: Platform, arch: Arch };
		const Extension = await LoadTestModule(Filename, Dependencies), TargetContext = { ...Context, subscriptions: [] };
		Extension.activate(TargetContext);
		try {
			Assert.equal(Notifications.at(-1).Level, "error");
			Assert(Notifications.at(-1).Msg.includes(`Install the ${Platform}-${Arch} package of Shave Format again.`));
			HasBinary = true;
			RelativeName = "extension";
			const Startup = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			Complete({ Kind: "spawnError" });
			await Startup;
			Assert.equal(Notifications.at(-1).Level, "error");
			Assert(Notifications.at(-1).Msg.startsWith("Shave Format: extension: Formatting was not applied:"));
			RelativeName = "folder/日本語\u202E.c";
			Assert(Notifications.at(-1).Msg.includes(`Install the ${Platform}-${Arch} package of Shave Format again.`));
			Selection = "Report Issue";
			const Initialized = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			Complete(
				{
					Kind: "completed",
					Code: 1,
					Stdout: Buffer.alloc(0),
					Stderr: "Error: formatting could not be completed (parser initialization failed)\n"
				}
			);
			await Initialized;
			await Promise.resolve();
			Assert.equal(Notifications.at(-1).Level, "error");
			Assert.equal(Stored.get(Uri.toString())[0].severity, 0);
			Assert(Notifications.at(-1).Msg.includes(`Install the ${Platform}-${Arch} package of Shave Format again.`));
			Assert.equal(Commands.at(-1)[1].issueTitle, "Formatting was not applied: parser initialization failed.");
			Assert.deepEqual(Object.keys(Commands.at(-1)[1]).sort(), ["extensionId", "issueTitle"]);
			// ワークスペース外の絶対パスは通知へ転記せず，安全化したファイル名だけを使う
			RelativeName = "/outside/private-folder/日本語\u202E.c";
			const Excess = Provider.provideDocumentFormattingEdits(Doc, {}, Cancellation().Token);
			Complete({ Kind: "overflow" });
			await Excess;
			await Promise.resolve();
			Assert(Notifications.at(-1).Msg.startsWith("Shave Format: 日本語?.c: Formatting was not applied:"));
			Assert(!Notifications.at(-1).Msg.includes("private-folder"));
			Assert.equal(Commands.at(-1)[1].issueTitle, "Formatting was not applied: formatter returned more output than its limit.");
			Assert.deepEqual(Object.keys(Commands.at(-1)[1]).sort(), ["extensionId", "issueTitle"]);
		} finally {
			for(const Subscription of TargetContext.subscriptions) Subscription.dispose();
			RelativeName = "folder/日本語\u202E.c";
			Selection = undefined;
		}
	}
	// 終了
	return;
}

/**
 * 正常結果と結果を適用しない経路を検査する
 * 要求数 N，テストケースと受信の総バイト数 B，子プロセスの総費用 F に対し O(N + B + F)
 * @return 全検査の完了
 * @throws AssertionError 検査結果が契約と異なる場合
 * @throws Error 呼出先で生成済の拡張機能の読込・初期化又は購読解除が失敗する場合
 * @throws SyntaxError 呼出先で読み込んだ拡張機能が有効な構文でない場合
 */
async function Main() {
	// 解決しない待機で検査の途中に終了した場合も失敗の終了コードにする
	process.exitCode = 1;
	// 拡張機能の操作の読込
	(
		{ ForDisplay, MaxInputBytes, RunFormatter } =
		await LoadTestModule(Path.resolve(__dirname, "../vscode-extension/out/FormatterProcess.js"))
	);
	await VerifySpawnFailures({ appendLine: () => {} });
	// 言語別設定を許す公開設定の照合
	const Manifest = JSON.parse(FileSystem.readFileSync(Path.resolve(__dirname, "../vscode-extension/package.json"), "utf8"));
	Assert.equal(Manifest.contributes.configuration.properties["shavefmt.chars"].scope, "language-overridable");
	// 行幅の説明は README と同じく，インデントを数えない事と０の意味を示す
	Assert.equal(
		Manifest.contributes.configuration.properties["shavefmt.chars"].description,
		"Maximum code characters per line, excluding indentation (0 = no width-based wrapping)"
	);
	Assert.equal(Manifest.contributes.configuration.properties["shavefmt.notifyLineEndingChanges"].default, true);
	// 検査対象のフォーマッターと要求の準備
	const Binary = process.argv[2] ?
	Path.resolve(process.argv[2]) :
	Path.resolve(__dirname, `../build/shavefmt${process.platform === "win32" ? ".exe" : ""}`);
	const Msgs = [], Channel = { appendLine: Msg => Msgs.push(Msg) }, Src = Buffer.from("int  x;\n");
	const Completed = await RunFormatter(Binary, Src, "normal", "c", 128, Cancellation().Token, Channel);
	Assert.equal(Completed.Kind, "completed");
	Assert.equal(Completed.Code, 0);
	Assert.equal(Completed.Stdout.toString(), "int x;\n");
	// BOM 付の本文の成功は BOM 無の UTF-8 で返り，BOM と異なる宣言を持つ本文は原文の儘見送られる（整形仕様 5.1）
	const Bom = Buffer.from([0XEF, 0XBB, 0XBF]);
	const Declared = Buffer.concat([Bom, Buffer.from("# coding: shift_jis\nalpha = \"表\"\n")]);
	const Decoded = await RunFormatter(
		Binary,
		Buffer.concat([Bom, Buffer.from("int  x; // 表\n")]),
		"decoded",
		"c",
		128,
		Cancellation().Token,
		Channel
	);
	Assert.equal(Decoded.Code, 0);
	Assert.equal(Decoded.Stdout.toString(), "int x; // 表\n");
	const Conflicting = await RunFormatter(Binary, Declared, "declared", "python", 128, Cancellation().Token, Channel);
	Assert.equal(Conflicting.Code, 0);
	Assert(Conflicting.Stdout.equals(Declared));
	Assert(Conflicting.Stderr.toString().includes("[skip] <stdin>: unsupported encoding\n"));
	const Rejected = await RunFormatter(Binary, Src, "invalid", "not-a-language", 128, Cancellation().Token, Channel);
	Assert.equal(Rejected.Kind, "completed");
	Assert.notEqual(Rejected.Code, 0);
	Assert.ok(Rejected.Stderr.length);
	const Missing = await RunFormatter(Binary + ".missing", Src, "missing", "c", 128, Cancellation().Token, Channel);
	Assert.equal(Missing.Kind, "spawnError");
	Assert.equal(Missing.ErrorCode, "ENOENT");
	Assert.ok(Msgs.some(Msg => Msg.startsWith("spawn failed:")));
	// 表示だけを変換し，起動失敗の区分と通常の日本語・補助面の文字を保つ（整形仕様 11.3）
	const Hidden = "\0\t\n\r\x1B\x7F\u0080\u00AD\u034F\u061C\u115F\u17B4\u180B\u200B\u2028\u2060\u3164" +
	"\uFE00\uFEFF\uFFA0\uFFF0\u{1BCA0}\u{1D173}\u{E0000}\uD800";
	Assert.equal(ForDisplay(Hidden), "?".repeat(25));
	Assert.equal(ForDisplay("日本語😀�"), "日本語😀�");
	Assert.equal(ForDisplay("a\uFFF9\uFFFA\uFFFBb"), "a???b");
	Assert.equal(ForDisplay("日本語\uFFFC\uFFFD"), "日本語\uFFFC\uFFFD");
	const Logs = [], UnsafePath = Binary + ".改行\n含む\u202E.missing";
	const Unsafe =
	await RunFormatter(UnsafePath, Src, "unsafe-path", "c", 128, Cancellation().Token, { appendLine: Msg => Logs.push(Msg) });
	Assert.equal(Unsafe.Kind, "spawnError");
	Assert.ok(Logs.some(Msg => Msg.includes(".改行?含む?.missing")));
	Assert.ok(Logs.every(Msg => !/[\x00-\x1F\x7F\u202E]/u.test(Msg)));
	const Cancelled = Cancellation(), Pending = RunFormatter(Binary, Src, "cancelled", "c", 128, Cancelled.Token, Channel);
	Cancelled.Cancel();
	Assert.equal((await Pending).Kind, "cancelled");
	// 同じドキュメントへの後の要求だけが結果を返す
	const First = RunFormatter(Binary, Src, "replaced", "c", 128, Cancellation().Token, Channel);
	const Second = RunFormatter(Binary, Src, "replaced", "c", 128, Cancellation().Token, Channel);
	const [Old, Latest] = await Promise.all([First, Second]);
	Assert.equal(Old.Kind, "cancelled");
	Assert.equal(Latest.Kind, "completed");
	Assert.equal(Latest.Code, 0);
	Assert.equal(Latest.Stdout.toString(), "int x;\n");
	await VerifyConcurrency(Channel);
	Assert(!Msgs.some(Msg => Msg.includes("too many formatting requests are queued")));
	await VerifyForcedTermination(Channel);
	await VerifyChangedDocument(Manifest.activationEvents.map(Event => Event.slice("onLanguage:".length)), Channel, Binary);
	console.log(
		"extension process: normal, failure, cancellation, replacement, serial scheduling, close, limits and diagnostics OK"
	);
	process.exitCode = 0;
	// 終了
	return;
}

Main().catch(
	E => {
		// 起動処理の失敗の通知
		console.error(E);
		process.exitCode = 1;
		// 終了
		return;
	}
);
