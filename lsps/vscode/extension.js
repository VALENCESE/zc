const path = require('path');
const vscode = require('vscode');
const { LanguageClient, TransportKind } = require('vscode-languageclient/node');

let client;

function activate(context) {
  const config = vscode.workspace.getConfiguration('zarc');
  const serverPath = config.get('lsp.serverPath') || context.asAbsolutePath(path.join('..', 'zarc-lsp', 'server.js'));
  const zcPath = config.get('zcPath') || 'zc';
  const serverOptions = {
    run: { command: 'node', args: [serverPath, '--stdio'], transport: TransportKind.stdio, options: { env: { ...process.env, ZARC_ZC: zcPath } } },
    debug: { command: 'node', args: [serverPath, '--stdio'], transport: TransportKind.stdio, options: { env: { ...process.env, ZARC_ZC: zcPath } } }
  };
  const clientOptions = {
    documentSelector: [{ scheme: 'file', language: 'zarc' }],
    synchronize: { fileEvents: vscode.workspace.createFileSystemWatcher('**/*.zrc') }
  };
  client = new LanguageClient('zarc', 'Zarc Language Server', serverOptions, clientOptions);
  context.subscriptions.push(client.start());
}

function deactivate() { return client ? client.stop() : undefined; }
module.exports = { activate, deactivate };
