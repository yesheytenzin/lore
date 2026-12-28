// Minimal VS Code client wiring `lore lsp --stdio` (tree-sitter grammar lives
// in grammar/tree-sitter and TextMate fallback in syntaxes/).
const { workspace } = require("vscode");
const { LanguageClient, TransportKind } = require("vscode-languageclient/node");

let client;
function activate(context) {
  const config = workspace.getConfiguration("lore");
  const command = config.get("serverPath", "lore");
  const serverOptions = {
    command,
    args: ["lsp", "--stdio"],
    transport: TransportKind.stdio,
  };
  client = new LanguageClient("lore", "Lore Language Server", serverOptions, {
    documentSelector: [{ scheme: "file", language: "lore" }],
  });
  context.subscriptions.push(client.start());
}
function deactivate() {
  return client ? client.stop() : undefined;
}
module.exports = { activate, deactivate };
