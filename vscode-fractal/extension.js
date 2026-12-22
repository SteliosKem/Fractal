// Connects VS Code to the compiler's language server (`Fractal lsp`): errors
// as you type, Go to Definition, Find References, Hover, symbols and Rename.
// Without a compiler, the highlighting still works.
"use strict";

const vscode = require("vscode");
const { LanguageClient, TransportKind } = require("vscode-languageclient/node");

/** @type {LanguageClient | undefined} */
let client;
/** @type {vscode.OutputChannel | undefined} */
let output;

async function start() {
  const config = vscode.workspace.getConfiguration("fractal");
  const command = config.get("compilerPath", "").trim() || "Fractal";
  const run = { command, args: ["lsp"], transport: TransportKind.stdio };
  const next = new LanguageClient(
    "fractal",
    "Fractal",
    { run, debug: run },
    {
      documentSelector: [{ scheme: "file", language: "fractal" }],
      initializationOptions: { singleFileStd: config.get("singleFileStandardLibrary", false) },
      outputChannel: output,
    },
  );
  client = next;
  try {
    await next.start();
  } catch (error) {
    if (client === next) client = undefined;
    output?.appendLine(`Couldn't start '${command} lsp': ${error}`);
    const choice = await vscode.window.showWarningMessage(
      `The Fractal compiler (${command}) didn't start as a language server, so there's only highlighting. Set where it is, or update it.`,
      "Open Settings",
    );
    if (choice) await vscode.commands.executeCommand("workbench.action.openSettings", "fractal.compilerPath");
  }
}

async function stop() {
  const running = client;
  client = undefined;
  await running?.stop().catch(() => {}); // it may never have started
}

// One restart at a time, in order.
let restarting = Promise.resolve();
function restart() {
  restarting = restarting.then(stop).then(start);
  return restarting;
}

function activate(context) {
  output = vscode.window.createOutputChannel("Fractal");
  context.subscriptions.push(
    output,
    vscode.commands.registerCommand("fractal.restartServer", restart),
    vscode.workspace.onDidChangeConfiguration((e) => {
      if (e.affectsConfiguration("fractal")) void restart();
    }),
  );
  void restart();
}

module.exports = { activate, deactivate: stop };
