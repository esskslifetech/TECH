const vscode = require('vscode');
function activate(context) {
  context.subscriptions.push(vscode.commands.registerCommand('tech.hello', () => vscode.window.showInformationMessage('TECH extension active')));
}
function deactivate() {}
module.exports = { activate, deactivate };
