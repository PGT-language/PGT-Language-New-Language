import * as vscode from 'vscode';
import { spawnSync } from 'child_process';
import { LanguageClient, LanguageClientOptions, ServerOptions } from 'vscode-languageclient/node';
import { registerHtml } from './html';

let client: LanguageClient | undefined;

interface ServerCommand {
  command: string;
  env: NodeJS.ProcessEnv;
}

function serverCommand(): ServerCommand {
  const config = vscode.workspace.getConfiguration('pgt');
  const command = config.get<string>('compilerPath') || 'pgt';
  const env: NodeJS.ProcessEnv = { ...process.env };
  const std = config.get<string>('stdPath');
  if (std) {
    env.PGT_STD = std;
  }
  return { command, env };
}

export function checkCompiler(command: string): string | undefined {
  const result = spawnSync(command, ['--help'], { encoding: 'utf8', timeout: 5000 });
  if (result.error) {
    return `cannot run "${command}": ${result.error.message}`;
  }
  const output = (result.stdout || '') + (result.stderr || '');
  if (!/\blsp\b/.test(output)) {
    return `"${command}" does not support "pgt lsp" (an old build?)`;
  }
  return undefined;
}

async function start(): Promise<void> {
  const { command, env } = serverCommand();
  const problem = checkCompiler(command);
  if (problem) {
    const action = await vscode.window.showErrorMessage(
      `PGT: ${problem}. Set "pgt.compilerPath" to a current pgt compiler.`,
      'Open Settings'
    );
    if (action === 'Open Settings') {
      await vscode.commands.executeCommand('workbench.action.openSettings', 'pgt.compilerPath');
    }
    return;
  }
  const serverOptions: ServerOptions = { command, args: ['lsp'], options: { env } };
  const clientOptions: LanguageClientOptions = {
    documentSelector: [{ scheme: 'file', language: 'pgt' }],
    synchronize: {
      fileEvents: vscode.workspace.createFileSystemWatcher('**/{*.pgt,pgt.mod}'),
    },
  };
  client = new LanguageClient('pgt', 'PGT Language Server', serverOptions, clientOptions);
  try {
    await client.start();
  } catch (err) {
    const message = err instanceof Error ? err.message : String(err);
    vscode.window.showErrorMessage(
      `PGT: cannot start the language server. Check the "pgt.compilerPath" setting. ${message}`
    );
  }
}

async function stop(): Promise<void> {
  if (client) {
    const current = client;
    client = undefined;
    await current.stop().catch(() => undefined);
  }
}

async function restart(): Promise<void> {
  await stop();
  await start();
}

export async function activate(context: vscode.ExtensionContext): Promise<void> {
  registerHtml(context);
  context.subscriptions.push(
    vscode.commands.registerCommand('pgt.restartServer', restart),
    vscode.workspace.onDidChangeConfiguration((e) => {
      if (e.affectsConfiguration('pgt.compilerPath') || e.affectsConfiguration('pgt.stdPath')) {
        void restart();
      }
    })
  );
  await start();
}

export function deactivate(): Promise<void> {
  return stop();
}
