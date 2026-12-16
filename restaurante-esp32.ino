// =====================================================================
//  RESTAURANTE ESP32 — Pedidos por mesa direto pra cozinha
//  Sistema completo rodando 100% num ESP32, sem servidor pago e sem
//  depender de internet (só da rede Wi-Fi local do restaurante).
//
//  Como funciona:
//   - O ESP32 se conecta na rede Wi-Fi NORMAL do restaurante (a mesma
//     que todo mundo usa) e fica acessível em http://restaurante.local
//   - Ao abrir http://restaurante.local, aparece uma página inicial
//     com 5 botões grandes (Garçom, Cozinha, Churrasco, Admin e Impressora).
//     Cada aparelho toca na sua estação uma vez e salva aquele
//     endereço nos favoritos/tela inicial.
//   - Quem faz o pedido é o GARÇOM, num celular ou tablet: ele abre a
//     tela do garçom, escolhe a mesa, monta o pedido e envia.
//     O cliente NÃO tem acesso ao cardápio (sem QR code na mesa).
//     Vários garçons podem usar ao mesmo tempo, cada um no seu aparelho.
//   - A cozinha abre a tela de pedidos pendentes num tablet/TV/computador,
//     em sequência de chegada (Pedido 1 = primeiro que chegou, Pedido 2...)
//   - O churrasqueiro tem a tela dele (/churrasco): INDIVIDUALIZADA
//     POR MESA — um cartão por mesa, na ordem de chegada ("Mesa 1"
//     com os churrascos dela, depois "Mesa 2"...), pra ele saber pra
//     qual mesa está despachando. Cada cartão mostra a quantidade
//     de pratos e o pedido COMPLETO da mesa (só leitura): as carnes
//     em destaque, na brasa, e também acompanhamentos, bebidas e
//     demais itens. Tem UM botão
//     só, "✔ Despachar pra cozinha": ficou pronto, ele clica, o
//     cartão sai e a cozinha recebe o alerta "🔥
//     Churrasco pronto — pode preparar o arroz!" (apita e pisca).
//   - Quando a cozinha termina, toca em "✅ Pronto — pode vir buscar":
//     o pedido sai da fila da cozinha e aparece na tela do garçom,
//     na lista "🔔 Prontos pra buscar" (apita e pisca). O garçom
//     busca o prato e toca em "Retirei" — aí o pedido conclui de vez.
//   - O dono edita o cardápio pela página de administração (/admin)
//     e vê o RELATÓRIO DO DIA em /relatorio (total vendido, ranking
//     de itens, total por mesa; imprimir, salvar CSV e fechar o dia)
//   - Um computador ligado à impressora térmica abre /impressora e
//     imprime cada pedido novo sozinho (ticket 58/80mm)
//   - Cardápio e pedidos ficam salvos na memória flash (LittleFS),
//     então não se perdem se faltar energia.
//   - Se o ESP32 não conseguir entrar na rede do restaurante, ele abre
//     uma rede de emergência "Restaurante-Config" pra não ficar
//     inacessível, e continua tentando reconectar sozinho.
//
//  Bibliotecas necessárias (instalar pelo Gerenciador de Bibliotecas
//  da Arduino IDE):
//   - ArduinoJson (versão 7.x)  -> buscar "ArduinoJson" (Benoit Blanchon)
//  O resto (WiFi, WebServer, LittleFS, ESPmDNS) já vem com o
//  pacote de placas ESP32.
//
//  Placa na Arduino IDE: "ESP32 Dev Module"
//  Esquema de partição: qualquer um com LittleFS (ex.: "Default 4MB
//  with spiffs" funciona; o LittleFS usa a mesma partição).
//
//  >>> ANTES DE GRAVAR: coloque o nome e a senha do Wi-Fi do
//      restaurante em WIFI_SSID / WIFI_SENHA, logo abaixo. <<<
// =====================================================================

#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <LittleFS.h>
#include <ArduinoJson.h>
#include <algorithm>  // std::sort (ranking do relatório)

// ------------------------- CONFIGURAÇÃO ------------------------------
// Wi-Fi NORMAL do restaurante (a rede que já existe lá). O ESP32 entra
// nela como um aparelho qualquer, e todo mundo na mesma rede acessa
// as telas. >>> TROQUE pelos dados reais antes de gravar. <<<
const char* WIFI_SSID  = "NomeDaRedeDoRestaurante";
const char* WIFI_SENHA = "senha-da-rede";

// Endereço fácil na rede: http://restaurante.local
// (se algum aparelho não abrir pelo nome, use o IP que aparece no
// Monitor Serial — dica: reserve um IP fixo pro ESP32 no roteador)
const char* NOME_MDNS = "restaurante";

// Rede de emergência: se o ESP32 não conseguir entrar na rede do
// restaurante em ~20 segundos, ele abre esta rede própria pra equipe
// conseguir acessar as telas em http://192.168.4.1 enquanto ele tenta
// reconectar sozinho. Quando a rede volta, a de emergência desliga.
const char* AP_EMERGENCIA_NOME = "Restaurante-Config";

const int   NUM_MESAS = 20;                    // mesas na grade do garçom (Mesa 1..20);
                                               // se mudar aqui, mude também o
                                               // TOTAL_MESAS no JS da PAGINA_GARCOM
const int   PINO_BUZZER = 25;                  // buzzer (opcional)
const int   PINO_LED    = 26;                  // LED de aviso (opcional)
const bool  USAR_BUZZER_LED = true;            // false desliga o aviso físico
const int   MAX_PEDIDOS_GUARDADOS = 400;       // pedidos lembrados (todos os estados);
                                               // alto pra caber o dia inteiro no relatório
const char* CATEGORIA_CHURRASCO = "Churrasco"; // categoria do cardápio que vai
                                               // pra tela do churrasco (/churrasco).
                                               // Tem que ser IGUAL à categoria
                                               // cadastrada no /admin.
// ---------------------------------------------------------------------

WebServer server(80);

// ------------------------- ESTRUTURAS --------------------------------
struct ItemPedido {
  String nome;
  int qtd;
  float preco;
  String categoria;           // categoria do cardápio (ex.: "Churrasco")
  int despachado = 0;         // unidades já despachadas pelo
                              // churrasqueiro (só itens de churrasco;
                              // mantido por compatibilidade — a tela
                              // dele despacha a mesa toda de uma vez)
};

struct Pedido {
  int numero;
  int mesa;
  int pratos;                 // quantidade de pratos/pessoas na mesa
  String tipo;                // "local" = consumir no local | "levar" = para levar
  String obs;
  unsigned long criadoEmMs;   // millis() de quando o pedido entrou
  long criadoEmEpoch = 0;     // data/hora real (NTP, UTC-3); 0 = sem hora
  bool impresso = false;      // ticket já saiu na impressora térmica
  bool impressaoExcluida = false;  // tirado da fila de impressão pelo
                              // botão "Excluir da fila" (o pedido
                              // continua na cozinha/relatório)
  // Fluxo do pedido: "pendente" (na cozinha/churrasco)
  //   -> "pronto-buscar" (cozinha chamou, garçom ainda não retirou)
  //   -> "concluido" (garçom retirou)
  String estado;
  bool pronto;                // compatibilidade: true quando saiu da
                              // fila da cozinha (pronto-buscar/concluido)
  bool churrascoFeito;        // o churrasqueiro já despachou a mesa
                              // (botão "✔ Despachar pra cozinha")
                              // (o pedido continua pendente na cozinha,
                              //  com o alerta pra preparar o arroz)
  std::vector<ItemPedido> itens;
};

std::vector<Pedido> pedidos;
int proximoNumero = 1;
String cardapioJson;          // cardápio atual (JSON em texto)

// Aviso sonoro/luminoso sem travar o programa
unsigned long avisoAteMs = 0;

// Cardápio padrão de exemplo (usado na primeira vez; depois vale o
// que estiver salvo no LittleFS, editável pela página /admin)
const char CARDAPIO_PADRAO[] PROGMEM = R"JSON(
{"itens":[
 {"nome":"Alcatra","preco":30.00,"categoria":"Churrasco","disponivel":true},
 {"nome":"Coxinha da asa","preco":30.00,"categoria":"Churrasco","disponivel":true},
 {"nome":"Porco","preco":30.00,"categoria":"Churrasco","disponivel":true},
 {"nome":"Toscana","preco":30.00,"categoria":"Churrasco","disponivel":true},
 {"nome":"Misto (duas opções de carne)","preco":40.00,"categoria":"Churrasco","disponivel":true},
 {"nome":"Mistão (três opções de carne)","preco":45.00,"categoria":"Churrasco","disponivel":true},
 {"nome":"Filé com bacon","preco":40.00,"categoria":"Churrasco","disponivel":true},
 {"nome":"Picanha","preco":60.00,"categoria":"Churrasco","disponivel":true},
 {"nome":"Arroz (baião ou cuxá)","preco":7.00,"categoria":"Porções Extras","disponivel":true},
 {"nome":"Farofa","preco":3.00,"categoria":"Porções Extras","disponivel":true},
 {"nome":"Vinagrete","preco":3.00,"categoria":"Porções Extras","disponivel":true},
 {"nome":"Purê","preco":3.00,"categoria":"Porções Extras","disponivel":true},
 {"nome":"Toscana (unidade)","preco":4.00,"categoria":"Porções Extras","disponivel":true},
 {"nome":"Coxinha da asa (unidade)","preco":5.00,"categoria":"Porções Extras","disponivel":true},
 {"nome":"Cebola assada (unidade)","preco":4.00,"categoria":"Porções Extras","disponivel":true},
 {"nome":"Batata frita","preco":18.00,"categoria":"Petiscos","disponivel":true},
 {"nome":"Alcatra (petisco)","preco":25.00,"categoria":"Petiscos","disponivel":true},
 {"nome":"Porco (petisco)","preco":25.00,"categoria":"Petiscos","disponivel":true},
 {"nome":"Coxinha da asa (petisco)","preco":25.00,"categoria":"Petiscos","disponivel":true},
 {"nome":"Toscana (petisco)","preco":25.00,"categoria":"Petiscos","disponivel":true},
 {"nome":"Misto (petisco, duas opções)","preco":32.00,"categoria":"Petiscos","disponivel":true},
 {"nome":"Mistão (petisco, três opções)","preco":38.00,"categoria":"Petiscos","disponivel":true},
 {"nome":"Filé com fritas","preco":60.00,"categoria":"Petiscos","disponivel":true},
 {"nome":"Frango à passarinho","preco":25.00,"categoria":"Petiscos","disponivel":true},
 {"nome":"Macarronada de carne ou frango (M)","preco":30.00,"categoria":"Lanches","disponivel":true},
 {"nome":"Brotinho à moda","preco":12.00,"categoria":"Lanches","disponivel":true},
 {"nome":"Brotinho de frango","preco":14.00,"categoria":"Lanches","disponivel":true},
 {"nome":"Adicional (lanche)","preco":3.00,"categoria":"Lanches","disponivel":true},
 {"nome":"Amstel 600ml","preco":9.00,"categoria":"Cervejas","disponivel":true},
 {"nome":"Devassa 600ml","preco":9.00,"categoria":"Cervejas","disponivel":true},
 {"nome":"Long neck (Corona, Stella e outras)","preco":10.00,"categoria":"Cervejas","disponivel":true},
 {"nome":"Skol 600ml","preco":10.00,"categoria":"Cervejas","disponivel":true},
 {"nome":"Brahma 600ml","preco":10.00,"categoria":"Cervejas","disponivel":true},
 {"nome":"Antarctica 600ml","preco":10.00,"categoria":"Cervejas","disponivel":true},
 {"nome":"Antarctica Original 600ml","preco":11.00,"categoria":"Cervejas","disponivel":true},
 {"nome":"Amstel Ultra 600ml","preco":11.00,"categoria":"Cervejas","disponivel":true},
 {"nome":"Stella 600ml","preco":13.00,"categoria":"Cervejas","disponivel":true},
 {"nome":"Stella Gold 600ml","preco":14.00,"categoria":"Cervejas","disponivel":true},
 {"nome":"Heineken 600ml","preco":14.00,"categoria":"Cervejas","disponivel":true},
 {"nome":"Corona 600ml","preco":15.00,"categoria":"Cervejas","disponivel":true},
 {"nome":"Suco de maracujá","preco":10.00,"categoria":"Sucos","disponivel":true},
 {"nome":"Suco de abacaxi","preco":10.00,"categoria":"Sucos","disponivel":true},
 {"nome":"Suco de goiaba","preco":10.00,"categoria":"Sucos","disponivel":true},
 {"nome":"Suco de graviola","preco":10.00,"categoria":"Sucos","disponivel":true},
 {"nome":"Suco de cupuaçu","preco":10.00,"categoria":"Sucos","disponivel":true},
 {"nome":"Jarra de suco","preco":30.00,"categoria":"Sucos","disponivel":true},
 {"nome":"Vitamina de graviola","preco":12.00,"categoria":"Vitaminas","disponivel":true},
 {"nome":"Vitamina de cupuaçu","preco":12.00,"categoria":"Vitaminas","disponivel":true},
 {"nome":"Vitamina de goiaba","preco":12.00,"categoria":"Vitaminas","disponivel":true},
 {"nome":"Água com gás","preco":5.00,"categoria":"Águas","disponivel":true},
 {"nome":"Água sem gás","preco":4.00,"categoria":"Águas","disponivel":true},
 {"nome":"Água de coco","preco":7.00,"categoria":"Águas","disponivel":true},
 {"nome":"Refrigerante lata","preco":6.00,"categoria":"Refrigerantes","disponivel":true},
 {"nome":"Refrigerante 1 litro","preco":10.00,"categoria":"Refrigerantes","disponivel":true},
 {"nome":"Refrigerante retornável 1L","preco":10.00,"categoria":"Refrigerantes","disponivel":true},
 {"nome":"Red Bull","preco":12.00,"categoria":"Refrigerantes","disponivel":true}
]}
)JSON";

// =====================================================================
//  PÁGINAS HTML (embutidas no programa)
// =====================================================================


// Página INICIAL (rota "/"): é a primeira tela ao abrir
// http://restaurante.local em qualquer aparelho. Quatro botões bem
// grandes, um pra cada estação — cada pessoa toca na sua uma vez e
// salva o endereço da sua tela nos favoritos/tela inicial do aparelho.
const char PAGINA_INICIAL[] PROGMEM = R"HTML(
<!DOCTYPE html>
<html lang="pt-BR">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Espaço Grill — Escolha sua tela</title>
<style>
  *{box-sizing:border-box;margin:0;padding:0}
  body{font-family:Arial,Helvetica,sans-serif;background:#fff8f0;color:#3a2a1a;min-height:100vh;padding:22px 16px 30px}
  header{text-align:center;margin:8px auto 24px;max-width:620px}
  header h1{font-size:32px;color:#8b2500}
  header p{font-size:17px;margin-top:8px;line-height:1.35}
  main{max-width:620px;margin:0 auto;display:grid;gap:16px}
  a.estacao{display:flex;align-items:center;gap:18px;text-decoration:none;color:#fff;border-radius:22px;padding:26px 24px;box-shadow:0 5px 16px rgba(58,42,26,.22)}
  a.estacao:active{transform:scale(.985)}
  .icone{font-size:52px;line-height:1;flex:0 0 auto}
  .nome{font-size:31px;font-weight:bold;line-height:1.1}
  .descricao{font-size:16px;line-height:1.3;margin-top:5px;opacity:.94}
  .garcom{background:#b33a00}
  .cozinha{background:#176b3a}
  .churrasco{background:#8f1d1d}
  .admin{background:#3f4a63}
  .impressora{background:#6b3fa0}
  footer{max-width:620px;margin:24px auto 0;text-align:center;font-size:15px;line-height:1.45;color:#6b5540}
  .link-sistema{max-width:620px;margin:22px auto 0;text-align:center;font-size:18px;color:#6b5540;line-height:1.5}
  .link-sistema a{color:#8b2500;font-weight:bold;font-size:21px}
  @media (min-width:760px){main{grid-template-columns:1fr 1fr}header h1{font-size:40px}}
</style>
</head>
<body>
<header>
  <h1>🍽️ Espaço Grill</h1>
  <p>Escolha a sua tela. Depois, salve o endereço nos favoritos ou na tela inicial deste aparelho.</p>
</header>
<main>
  <a class="estacao garcom" href="/garcom">
    <span class="icone">🧑‍🍳</span>
    <span><span class="nome">Garçom</span><span class="descricao" style="display:block">Fazer pedidos por mesa</span></span>
  </a>
  <a class="estacao cozinha" href="/cozinha">
    <span class="icone">🍳</span>
    <span><span class="nome">Cozinha</span><span class="descricao" style="display:block">Pedidos pendentes em sequência</span></span>
  </a>
  <a class="estacao churrasco" href="/churrasco">
    <span class="icone">🔥</span>
    <span><span class="nome">Churrasco</span><span class="descricao" style="display:block">Mesas aguardando na brasa</span></span>
  </a>
  <a class="estacao admin" href="/admin">
    <span class="icone">⚙️</span>
    <span><span class="nome">Admin</span><span class="descricao" style="display:block">Cardápio e relatório do dia</span></span>
  </a>
  <a class="estacao impressora" href="/impressora">
    <span class="icone">🖨️</span>
    <span><span class="nome">Impressora</span><span class="descricao" style="display:block">Imprimir pedidos na térmica</span></span>
  </a>
</main>
<p class="link-sistema">🔗 Link do sistema:<br><a href="https://tinyurl.com/espaco-grill">tinyurl.com/espaco-grill</a></p>
<footer>Cada aparelho usa só a sua tela: garçom, cozinha, churrasqueiro ou administração.</footer>
</body>
</html>
)HTML";

// Tela do GARÇOM (rota "/garcom"): fica no celular/tablet do
// garçom — o cliente não tem acesso. Primeiro ele escolhe a mesa na
// grade (Mesa 1..NUM_MESAS), depois a quantidade de pratos, monta o
// pedido no cardápio e envia. Vários garçons podem usar ao mesmo
// tempo, cada um no seu aparelho. O número de mesas vai embutido
// no JS da página (TOTAL_MESAS, manter igual ao NUM_MESAS do topo)
// pra página ser servida direto da PROGMEM com send_P, sem copiar
// pra RAM — copiar a página inteira pra uma String pode estourar/
// fragmentar a RAM e entregar a página truncada no celular.
const char PAGINA_GARCOM[] PROGMEM = R"HTML(
<!DOCTYPE html>
<html lang="pt-BR">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Garçom — Novo pedido</title>
<style>
  *{box-sizing:border-box;margin:0;padding:0}
  body{font-family:Arial,Helvetica,sans-serif;background:#fff8f0;color:#3a2a1a;padding-bottom:110px}
  header{background:#8b2500;color:#fff;padding:18px 16px;text-align:center}
  header h1{font-size:26px}
  header p{opacity:.9;font-size:14px;margin-top:4px}
  h2.titulo-mesas{margin:22px 14px 12px;color:#8b2500;font-size:22px;text-align:center}
  .grade-mesas{display:grid;grid-template-columns:repeat(auto-fill,minmax(96px,1fr));gap:12px;margin:0 14px}
  .mesa-btn{padding:22px 6px;border:2px solid #e0c9a6;border-radius:14px;background:#fff;font-size:19px;font-weight:bold;color:#8b2500;cursor:pointer;box-shadow:0 2px 8px rgba(0,0,0,.06)}
  .mesa-btn:active{background:#e67e22;color:#fff}
  .mesa-btn.ocupada{background:#c0392b;border-color:#922b21;color:#fff}
  .mesa-btn.ocupada:active{background:#922b21;color:#fff}
  .mesa-btn small{display:block;font-size:13px;font-weight:bold;margin-top:5px;line-height:1.25}
  .mesas-ocupadas{margin:0 14px;background:#fdedec;border:2px solid #e6b0aa;color:#922b21;border-radius:12px;padding:12px 14px;font-size:18px;font-weight:bold;text-align:center}
  .barra-mesa{display:flex;align-items:center;gap:12px;margin:14px}
  .voltar{padding:12px 18px;border:2px solid #e0c9a6;border-radius:10px;background:#fff;font-size:16px;font-weight:bold;color:#8b2500;cursor:pointer}
  .mesa-atual{font-size:26px;font-weight:bold;color:#8b2500}
  .pratos-box{background:#fff;margin:14px;padding:14px;border-radius:12px;box-shadow:0 2px 8px rgba(0,0,0,.08);display:flex;align-items:center;justify-content:space-between;gap:10px}
  .pratos-box label{font-weight:bold}
  .pratos-ajuda{font-size:13px;color:#8a7a63;margin-top:2px}
  .tipo-box{display:grid;grid-template-columns:1fr 1fr;gap:12px;margin:14px}
  .tipo-btn{padding:20px 8px;border:3px solid #e0c9a6;border-radius:14px;background:#fff;font-size:19px;font-weight:bold;color:#8b2500;cursor:pointer}
  .tipo-btn.ativo{background:#27ae60;border-color:#27ae60;color:#fff}
  .tipo-btn.ativo.levar{background:#e67e22;border-color:#e67e22}
  h2.categoria{margin:22px 14px 8px;color:#8b2500;font-size:20px;border-bottom:2px solid #f0d9b5;padding-bottom:4px}
  .item{background:#fff;margin:8px 14px;padding:14px;border-radius:12px;box-shadow:0 2px 8px rgba(0,0,0,.06);display:flex;justify-content:space-between;align-items:center;gap:10px}
  .item .nome{font-size:16px}
  .item .preco{color:#b3541e;font-weight:bold;margin-top:4px}
  .qtd{display:flex;align-items:center;gap:8px}
  .qtd button{width:38px;height:38px;border:none;border-radius:50%;background:#e67e22;color:#fff;font-size:22px;cursor:pointer}
  .qtd button:active{background:#c65d00}
  .qtd span{min-width:24px;text-align:center;font-size:18px;font-weight:bold}
  .obs{margin:18px 14px}
  .obs label{font-weight:bold;display:block;margin-bottom:6px}
  .obs textarea{width:100%;padding:12px;border:2px solid #e0c9a6;border-radius:10px;font-size:16px;min-height:64px}
  .rodape{position:fixed;bottom:0;left:0;right:0;background:#fff;padding:14px;box-shadow:0 -3px 12px rgba(0,0,0,.12);display:none}
  .rodape .total{display:flex;justify-content:space-between;font-size:18px;font-weight:bold;margin-bottom:10px}
  .enviar{width:100%;padding:16px;border:none;border-radius:12px;background:#27ae60;color:#fff;font-size:19px;font-weight:bold;cursor:pointer}
  .enviar:disabled{background:#bdbdbd}
  .confirmacao{display:none;text-align:center;padding:50px 24px}
  .confirmacao .ok{font-size:70px}
  .confirmacao h2{color:#27ae60;margin:14px 0 8px;font-size:28px}
  .confirmacao .numero{font-size:22px;font-weight:bold;margin:10px 0}
  .novo{margin-top:26px;padding:16px 34px;border:none;border-radius:12px;background:#e67e22;color:#fff;font-size:18px;font-weight:bold;cursor:pointer}
  .prontos-buscar{display:none;margin:14px;background:#e8f8f0;border:3px solid #27ae60;border-radius:14px;padding:14px;box-shadow:0 3px 12px rgba(39,174,96,.25)}
  .prontos-buscar h2{color:#1e8449;font-size:22px;margin-bottom:10px}
  .pronto-buscar-item{display:flex;justify-content:space-between;align-items:center;gap:12px;background:#fff;border-radius:10px;padding:12px 14px;margin-bottom:8px}
  .pronto-buscar-item.novo{animation:piscar-buscar 1s ease-in-out 6}
  @keyframes piscar-buscar{50%{background:#fff3cd}}
  .pronto-buscar-mesa{font-size:21px;font-weight:bold;color:#1e8449}
  .pronto-buscar-itens{font-size:14px;color:#666;margin-top:2px}
  .retirei{padding:14px 20px;border:none;border-radius:10px;background:#27ae60;color:#fff;font-size:17px;font-weight:bold;cursor:pointer;flex-shrink:0}
  .retirei:active{background:#1e8449}
  .ativar-som-overlay{position:fixed;inset:0;background:rgba(20,12,6,.88);z-index:1000;display:flex;flex-direction:column;align-items:center;justify-content:center;gap:18px;padding:24px;text-align:center}
  .ativar-som-btn{background:#27ae60;color:#fff;border:none;border-radius:18px;padding:28px 36px;font-size:28px;font-weight:bold;cursor:pointer;box-shadow:0 8px 30px rgba(0,0,0,.45);animation:pulsar-som 1.2s ease-in-out infinite;max-width:92vw}
  .ativar-som-btn:active{background:#1e8449}
  @keyframes pulsar-som{50%{transform:scale(1.05)}}
  .ativar-som-overlay p{color:#fff;font-size:18px;max-width:480px}
</style>
</head>
<body>
<!-- O navegador bloqueia som automático: este botão libera o bip -->
<div class="ativar-som-overlay" id="ativar-som">
  <button class="ativar-som-btn" onclick="document.getElementById('ativar-som').style.display='none';if(window.ativarSom)ativarSom();">🔊 Toque aqui para ativar o som</button>
  <p>Assim o bip toca quando a cozinha chamar pra buscar o prato.</p>
</div>
<header>
  <h1>🧑‍🍳 Pedidos — Garçom</h1>
  <p id="subtitulo">Escolha a mesa para começar o pedido</p>
</header>

<!-- Pedidos que a cozinha já chamou: garçom busca e toca em Retirei -->
<div class="prontos-buscar" id="prontos-buscar">
  <h2>🔔 Prontos pra buscar (<span id="prontos-buscar-qtd">0</span>)</h2>
  <div id="prontos-buscar-lista"></div>
</div>

<!-- Passo 1: escolher a mesa -->
<div id="tela-mesas">
  <h2 class="titulo-mesas">Qual é a mesa?</h2>
  <div class="mesas-ocupadas" id="mesas-ocupadas">🔴 Mesas ocupadas: 0 de 20</div>
  <div class="grade-mesas" id="grade-mesas" style="margin-top:12px"></div>
</div>

<!-- Passo 2: montar o pedido da mesa escolhida -->
<div id="tela-pedido" style="display:none">
  <div class="barra-mesa">
    <button class="voltar" onclick="voltarParaMesas()">← Mesas</button>
    <span class="mesa-atual" id="mesa-atual"></span>
  </div>
  <div class="pratos-box">
    <div><label>Quantidade de pratos</label>
    <div class="pratos-ajuda">Quantas pessoas vão comer na mesa</div></div>
    <div class="qtd"><button onclick="mudarPratos(-1)">−</button>
    <span id="pratos">1</span>
    <button onclick="mudarPratos(1)">+</button></div>
  </div>
  <div class="tipo-box">
    <button class="tipo-btn ativo" id="tipo-local" onclick="escolherTipo('local')">🍽️ Consumir no local</button>
    <button class="tipo-btn levar" id="tipo-levar" onclick="escolherTipo('levar')">🛍️ Para levar</button>
  </div>
  <div id="cardapio"><p style="text-align:center;padding:30px">Carregando cardápio...</p></div>
  <div class="obs">
    <label for="obs">Observação (opcional)</label>
    <textarea id="obs" placeholder="Ex.: sem cebola, ponto da carne malpassado..."></textarea>
  </div>
</div>
<div class="rodape" id="rodape">
  <div class="total"><span>Total</span><span id="total">R$ 0,00</span></div>
  <button class="enviar" id="btn-enviar" disabled onclick="enviarPedido()">Enviar pedido</button>
</div>

<!-- Passo 3: confirmação -->
<div class="confirmacao" id="tela-confirmacao">
  <div class="ok">✅</div>
  <h2>Pedido enviado!</h2>
  <p class="numero" id="conf-numero"></p>
  <p id="conf-mesa"></p>
  <p style="margin-top:10px">A cozinha já recebeu.</p>
  <button class="novo" onclick="novoPedido()">➕ Novo pedido</button>
</div>

<script>
const TOTAL_MESAS = 20;  // manter igual ao NUM_MESAS do topo do sketch
let itens = [];
let carrinho = {}; // indice -> quantidade
let pratos = 1;    // quantidade de pratos/pessoas na mesa
let tipo = 'local'; // 'local' = consumir no local | 'levar' = para levar
let mesaSelecionada = 0;
let mesasOcupadas = {};  // mesa -> {pedidos, pratos} (pedidos não concluídos)

// --- Prontos pra buscar: a cozinha chama, o garçom retira ---
let prontosVistos = new Set();  // pedidos já avisados (pra apitar só nos novos)
let primeiraBuscaProntos = true;
// --- Som (bip) ---
// O navegador só libera áudio depois que a pessoa toca na tela.
// Por isso a tela abre com o botão grande "Toque aqui para ativar
// o som": o primeiro toque cria/retoma o AudioContext, toca um
// bip de teste e o botão some. Depois disso, os bips de pedido
// novo/alerta tocam sozinhos.
let audioCtx = null;
let somAtivado = false;

function ativarSom(){
  // Fecha a tela primeiro: se o navegador bloquear o audio
  // (acesso por http no IP da rede), a tela nunca fica travada.
  const overlay = document.getElementById('ativar-som');
  if (overlay) overlay.style.display = 'none';
  try{
    if (!audioCtx) audioCtx = new (window.AudioContext || window.webkitAudioContext)();
    if (audioCtx.state === 'suspended') audioCtx.resume();
    somAtivado = true;
    apitar();  // bip de teste: a pessoa ouve que o som liberou
  }catch(e){ /* sem bip neste aparelho; o resto funciona normal */ }
}

// Se o navegador suspender o áudio (tela apagada, troca de aba),
// qualquer toque seguinte retoma o contexto.
document.addEventListener('click', () => {
  // Se a tela de som foi fechada antes do script carregar, o
  // primeiro toque em qualquer lugar ainda libera o bip.
  try{
    if (!audioCtx) audioCtx = new (window.AudioContext || window.webkitAudioContext)();
    if (audioCtx.state === 'suspended') audioCtx.resume();
    somAtivado = true;
  }catch(e){}
});

function apitar(){
  if (!audioCtx) return;
  if (audioCtx.state === 'suspended') audioCtx.resume();
  [0, 0.25, 0.5].forEach(atraso => {
    const osc = audioCtx.createOscillator();
    const ganho = audioCtx.createGain();
    osc.frequency.value = 1046;   // apito mais agudo que o da cozinha
    osc.connect(ganho); ganho.connect(audioCtx.destination);
    const t = audioCtx.currentTime + atraso;
    ganho.gain.setValueAtTime(0.25, t);
    ganho.gain.exponentialRampToValueAtTime(0.001, t + 0.2);
    osc.start(t); osc.stop(t + 0.22);
  });
}

async function atualizarProntosBuscar(){
  try{
    const r = await fetch('/api/pedidos');
    const dados = await r.json();
    const prontos = dados.pedidos
      .filter(p => p.estado === 'pronto-buscar')
      .sort((a, b) => a.numero - b.numero);

    // Mesa ocupada = pedido pendente ou pronto pra buscar ainda não
    // retirado. Quando o último pedido da mesa é concluído, ela
    // volta sozinha à cor normal no próximo ciclo (3s).
    mesasOcupadas = {};
    dados.pedidos.forEach(p => {
      if (p.estado !== 'pendente' && p.estado !== 'pronto-buscar') return;
      if (!mesasOcupadas[p.mesa]) mesasOcupadas[p.mesa] = {pedidos: 0, pratos: 0};
      mesasOcupadas[p.mesa].pedidos++;
      mesasOcupadas[p.mesa].pratos += p.pratos || 0;
    });
    desenharMesas();

    // Apita/pisca só quando entra um pronto novo (não na abertura da tela)
    const novos = prontos.filter(p => !prontosVistos.has(p.numero));
    if (!primeiraBuscaProntos && novos.length) apitar();
    primeiraBuscaProntos = false;
    prontosVistos = new Set(prontos.map(p => p.numero));

    const secao = document.getElementById('prontos-buscar');
    secao.style.display = prontos.length ? 'block' : 'none';
    document.getElementById('prontos-buscar-qtd').textContent = prontos.length;
    document.getElementById('prontos-buscar-lista').innerHTML = prontos.map(p =>
      '<div class="pronto-buscar-item' + (novos.includes(p) ? ' novo' : '') + '">' +
      '<div><div class="pronto-buscar-mesa">Mesa ' + p.mesa + ' — ' +
      (p.pratos || 1) + ((p.pratos || 1) === 1 ? ' prato' : ' pratos') + '</div>' +
      '<div class="pronto-buscar-itens">Pedido nº ' + p.numero + ': ' +
      p.itens.map(i => i.qtd + 'x ' + i.nome).join(', ') + '</div></div>' +
      '<button class="retirei" onclick="marcarRetirado(' + p.numero + ')">Retirei</button></div>'
    ).join('');
  }catch(e){ /* sem conexão momentânea: tenta de novo no próximo ciclo */ }
}

async function marcarRetirado(numero){
  try{
    await fetch('/api/pedido/retirado', {
      method: 'POST',
      headers: {'Content-Type': 'application/json'},
      body: JSON.stringify({numero: numero})
    });
    atualizarProntosBuscar();
  }catch(e){ alert('Não consegui confirmar a retirada. Confira a conexão.'); }
}

function reais(v){ return 'R$ ' + v.toFixed(2).replace('.', ','); }

function desenharMesas(){
  let html = '';
  for (let m = 1; m <= TOTAL_MESAS; m++){
    const oc = mesasOcupadas[m];
    html += '<button class="mesa-btn' + (oc ? ' ocupada' : '') +
      '" onclick="escolherMesa(' + m + ')">Mesa ' + m +
      (oc ? '<small>🔴 ' + oc.pedidos + (oc.pedidos === 1 ? ' pedido' : ' pedidos') +
        ' · ' + oc.pratos + (oc.pratos === 1 ? ' prato' : ' pratos') + '</small>' : '') +
      '</button>';
  }
  document.getElementById('grade-mesas').innerHTML = html;
  const contador = document.getElementById('mesas-ocupadas');
  if (contador) contador.textContent =
    '🔴 Mesas ocupadas: ' + Object.keys(mesasOcupadas).length + ' de ' + TOTAL_MESAS;
}

function mostrarTela(id){
  ['tela-mesas','tela-pedido','tela-confirmacao'].forEach(t =>
    document.getElementById(t).style.display = (t === id) ? 'block' : 'none');
  document.getElementById('rodape').style.display =
    (id === 'tela-pedido') ? 'block' : 'none';
  window.scrollTo(0,0);
}

function escolherMesa(mesa){
  mesaSelecionada = mesa;
  document.getElementById('mesa-atual').textContent = 'Mesa ' + mesa;
  document.getElementById('subtitulo').textContent = 'Monte o pedido da Mesa ' + mesa;
  mostrarTela('tela-pedido');
}

function voltarParaMesas(){
  limparPedido();
  document.getElementById('subtitulo').textContent = 'Escolha a mesa para começar o pedido';
  mostrarTela('tela-mesas');
}

function novoPedido(){ voltarParaMesas(); }

function limparPedido(){
  carrinho = {};
  pratos = 1;
  escolherTipo('local');   // padrão: consumir no local
  mesaSelecionada = 0;
  document.getElementById('pratos').textContent = '1';
  document.getElementById('obs').value = '';
  desenharCardapio();
}

function escolherTipo(novoTipo){
  tipo = novoTipo;
  document.getElementById('tipo-local').classList.toggle('ativo', tipo === 'local');
  document.getElementById('tipo-levar').classList.toggle('ativo', tipo === 'levar');
}

function mudarPratos(delta){
  pratos = Math.min(50, Math.max(1, pratos + delta));
  document.getElementById('pratos').textContent = pratos;
}

async function carregarCardapio(){
  try{
    const r = await fetch('/api/cardapio');
    const dados = await r.json();
    itens = dados.itens.filter(i => i.disponivel);
    desenharCardapio();
  }catch(e){
    document.getElementById('cardapio').innerHTML =
      '<p style="text-align:center;padding:30px">Não consegui carregar o cardápio. Confira se o aparelho está na rede Wi-Fi do restaurante e recarregue a página.</p>';
  }
}

function desenharCardapio(){
  const categorias = [...new Set(itens.map(i => i.categoria))];
  let html = '';
  for (const cat of categorias){
    html += '<h2 class="categoria">' + cat + '</h2>';
    itens.forEach((item, idx) => {
      if (item.categoria !== cat) return;
      const q = carrinho[idx] || 0;
      html += '<div class="item"><div><div class="nome">' + item.nome + '</div>' +
        '<div class="preco">' + reais(item.preco) + '</div></div>' +
        '<div class="qtd"><button onclick="mudar(' + idx + ',-1)">−</button>' +
        '<span id="qtd-' + idx + '">' + q + '</span>' +
        '<button onclick="mudar(' + idx + ',1)">+</button></div></div>';
    });
  }
  document.getElementById('cardapio').innerHTML = html;
  atualizarTotal();
}

function mudar(idx, delta){
  carrinho[idx] = Math.max(0, (carrinho[idx] || 0) + delta);
  document.getElementById('qtd-' + idx).textContent = carrinho[idx];
  atualizarTotal();
}

function atualizarTotal(){
  let total = 0, qtdItens = 0;
  for (const idx in carrinho){
    total += itens[idx].preco * carrinho[idx];
    qtdItens += carrinho[idx];
  }
  document.getElementById('total').textContent = reais(total);
  const btn = document.getElementById('btn-enviar');
  btn.disabled = qtdItens === 0;
  btn.textContent = mesaSelecionada
    ? 'Enviar pedido da Mesa ' + mesaSelecionada : 'Enviar pedido';
}

async function enviarPedido(){
  if (!mesaSelecionada){ alert('Escolha a mesa primeiro.'); return; }
  const lista = [];
  for (const idx in carrinho){
    if (carrinho[idx] > 0)
      lista.push({nome: itens[idx].nome, qtd: carrinho[idx], preco: itens[idx].preco,
                  categoria: itens[idx].categoria});
  }
  const btn = document.getElementById('btn-enviar');
  btn.disabled = true; btn.textContent = 'Enviando...';
  try{
    const r = await fetch('/api/pedido', {
      method: 'POST',
      headers: {'Content-Type': 'application/json'},
      body: JSON.stringify({mesa: mesaSelecionada, pratos: pratos, tipo: tipo, itens: lista,
                            obs: document.getElementById('obs').value.trim()})
    });
    const dados = await r.json();
    document.getElementById('conf-numero').textContent = 'Pedido nº ' + dados.numero;
    document.getElementById('conf-mesa').textContent =
      'Mesa ' + mesaSelecionada + ' — ' + pratos + (pratos === 1 ? ' prato' : ' pratos') +
      (tipo === 'levar' ? ' · 🛍️ PARA LEVAR' : ' · 🍽️ NO LOCAL');
    mostrarTela('tela-confirmacao');
    atualizarProntosBuscar();  // mesa recém-pedida já fica vermelha
  }catch(e){
    alert('Não consegui enviar. Confira a conexão com a rede do restaurante e tente de novo.');
    btn.disabled = false;
    atualizarTotal();
  }
}

desenharMesas();
carregarCardapio();
atualizarProntosBuscar();
setInterval(atualizarProntosBuscar, 3000);
</script>
</body>
</html>
)HTML";

const char PAGINA_COZINHA[] PROGMEM = R"HTML(
<!DOCTYPE html>
<html lang="pt-BR">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Cozinha — Pedidos pendentes</title>
<style>
  *{box-sizing:border-box;margin:0;padding:0}
  body{font-family:Arial,Helvetica,sans-serif;background:#1e1e24;color:#f5f5f5;padding:18px}
  header{display:flex;justify-content:space-between;align-items:center;margin-bottom:18px;flex-wrap:wrap;gap:10px}
  h1{font-size:30px}
  .contador{background:#e67e22;color:#fff;padding:8px 18px;border-radius:30px;font-size:19px;font-weight:bold}
  .grade{display:grid;grid-template-columns:repeat(auto-fill,minmax(300px,1fr));gap:16px}
  .pedido{background:#fff;color:#222;border-radius:14px;padding:18px;border-top:10px solid #27ae60}
  .pedido.atrasado{border-top-color:#e74c3c}
  .pedido.novo{animation:piscar 1s ease-in-out 6}
  @keyframes piscar{50%{background:#fff3cd}}
  .cabeca{display:flex;justify-content:space-between;align-items:center;margin-bottom:10px;gap:10px}
  .posicao{background:#27ae60;color:#fff;font-size:24px;font-weight:bold;border-radius:50%;width:52px;height:52px;display:flex;align-items:center;justify-content:center;flex-shrink:0}
  .atrasado .posicao{background:#e74c3c}
  .sequencia{font-size:26px;font-weight:bold;color:#b3541e;line-height:1.1}
  .mesa{font-size:24px;font-weight:bold}
  .numero{color:#888;font-size:16px}
  .tempo{font-size:16px;font-weight:bold;color:#27ae60}
  .atrasado .tempo{color:#e74c3c}
  ul{list-style:none;margin:8px 0}
  li{font-size:19px;padding:5px 0;border-bottom:1px dashed #ddd}
  li b{color:#b3541e}
  .obs{background:#fff3cd;border:1px solid #f0d9a0;border-radius:8px;padding:10px;font-size:16px;margin:10px 0}
  .alerta-arroz{background:#c0392b;color:#fff;border-radius:10px;padding:14px 10px;font-size:20px;font-weight:bold;margin:10px 0;text-align:center;animation:pulsar-alerta 1s ease-in-out infinite}
  @keyframes pulsar-alerta{50%{background:#e67e22;transform:scale(1.02)}}
  .pedido.com-alerta{border-top-color:#c0392b;box-shadow:0 0 0 3px #c0392b}
  .pronto{width:100%;padding:15px;border:none;border-radius:10px;background:#27ae60;color:#fff;font-size:19px;font-weight:bold;cursor:pointer;margin-top:8px}
  .pronto:active{background:#1e8449}
  .vazio{text-align:center;padding:70px 20px;font-size:24px;color:#aaa}
  h2.prontos-titulo{margin:34px 0 12px;color:#aaa;font-size:20px}
  .pronto-item{background:#2a2a33;border-radius:10px;padding:12px 16px;margin-bottom:8px;color:#bbb;font-size:16px}
  .aviso-som{font-size:14px;color:#aaa}
  .totais{background:#2a2a33;border:2px solid #e67e22;border-radius:14px;padding:16px 18px;margin:14px 0 20px}
  .totais h2{font-size:21px;margin-bottom:12px;color:#ffb26b}
  .totais-grade{display:grid;grid-template-columns:repeat(auto-fill,minmax(230px,1fr));gap:8px 22px}
  .total-item{display:flex;justify-content:space-between;align-items:baseline;gap:10px;font-size:19px;padding:6px 0;border-bottom:1px dashed #444}
  .total-item b{font-size:27px;color:#ffb26b;white-space:nowrap}
  .total-pratos{margin-top:14px;padding-top:12px;border-top:2px solid #444;font-size:21px;font-weight:bold}
  .total-pratos b{font-size:30px;color:#2ecc71}
  .totais-vazio{color:#aaa;font-size:17px}
  .ativar-som-overlay{position:fixed;inset:0;background:rgba(20,12,6,.88);z-index:1000;display:flex;flex-direction:column;align-items:center;justify-content:center;gap:18px;padding:24px;text-align:center}
  .ativar-som-btn{background:#27ae60;color:#fff;border:none;border-radius:18px;padding:28px 36px;font-size:28px;font-weight:bold;cursor:pointer;box-shadow:0 8px 30px rgba(0,0,0,.45);animation:pulsar-som 1.2s ease-in-out infinite;max-width:92vw}
  .ativar-som-btn:active{background:#1e8449}
  @keyframes pulsar-som{50%{transform:scale(1.05)}}
  .ativar-som-overlay p{color:#fff;font-size:18px;max-width:480px}
</style>
</head>
<body>
<!-- O navegador bloqueia som automático: este botão libera o bip -->
<div class="ativar-som-overlay" id="ativar-som">
  <button class="ativar-som-btn" onclick="document.getElementById('ativar-som').style.display='none';if(window.ativarSom)ativarSom();">🔊 Toque aqui para ativar o som</button>
  <p>Assim o bip toca quando chegar pedido novo ou o churrasco ficar pronto.</p>
</div>
<header>
  <h1>👨‍🍳 Cozinha — Pedidos pendentes</h1>
  <div class="contador" id="contador">0 pendentes</div>
</header>
<p class="aviso-som">Os pedidos ficam em sequência de chegada: o Pedido 1 é o primeiro que chegou, o próximo a sair.</p>
<div class="totais">
  <h2>🧮 Soma pra separar (todos os pendentes)</h2>
  <div id="totais-conteudo"></div>
</div>
<div class="grade" id="pendentes"></div>
<div class="vazio" id="vazio" style="display:none">Nenhum pedido pendente 🎉</div>
<h2 class="prontos-titulo">🔔 Aguardando o garçom buscar</h2>
<div id="aguardando"></div>
<h2 class="prontos-titulo">Concluídos recentes (garçom já retirou)</h2>
<div id="prontos"></div>

<script>
let maiorNumeroVisto = 0;
let churrascoAvisados = new Set();  // pedidos cujo alerta do arroz já apitou
let primeiraAtualizacao = true;
// --- Som (bip) ---
// O navegador só libera áudio depois que a pessoa toca na tela.
// Por isso a tela abre com o botão grande "Toque aqui para ativar
// o som": o primeiro toque cria/retoma o AudioContext, toca um
// bip de teste e o botão some. Depois disso, os bips de pedido
// novo/alerta tocam sozinhos.
let audioCtx = null;
let somAtivado = false;

function ativarSom(){
  // Fecha a tela primeiro: se o navegador bloquear o audio
  // (acesso por http no IP da rede), a tela nunca fica travada.
  const overlay = document.getElementById('ativar-som');
  if (overlay) overlay.style.display = 'none';
  try{
    if (!audioCtx) audioCtx = new (window.AudioContext || window.webkitAudioContext)();
    if (audioCtx.state === 'suspended') audioCtx.resume();
    somAtivado = true;
    apitar();  // bip de teste: a pessoa ouve que o som liberou
  }catch(e){ /* sem bip neste aparelho; o resto funciona normal */ }
}

// Se o navegador suspender o áudio (tela apagada, troca de aba),
// qualquer toque seguinte retoma o contexto.
document.addEventListener('click', () => {
  // Se a tela de som foi fechada antes do script carregar, o
  // primeiro toque em qualquer lugar ainda libera o bip.
  try{
    if (!audioCtx) audioCtx = new (window.AudioContext || window.webkitAudioContext)();
    if (audioCtx.state === 'suspended') audioCtx.resume();
    somAtivado = true;
  }catch(e){}
});

function apitar(){
  if (!audioCtx) return;
  if (audioCtx.state === 'suspended') audioCtx.resume();
  [0, 0.25, 0.5].forEach(atraso => {
    const osc = audioCtx.createOscillator();
    const ganho = audioCtx.createGain();
    osc.frequency.value = 880;
    osc.connect(ganho); ganho.connect(audioCtx.destination);
    const t = audioCtx.currentTime + atraso;
    ganho.gain.setValueAtTime(0.25, t);
    ganho.gain.exponentialRampToValueAtTime(0.001, t + 0.2);
    osc.start(t); osc.stop(t + 0.22);
  });
}

// Estado do pedido com compatibilidade: pedidos antigos só têm o
// campo "pronto" (true = concluído, false = pendente).
function estadoDe(p){
  return p.estado || (p.pronto ? 'concluido' : 'pendente');
}

function tempoTexto(seg){
  if (seg < 60) return 'agora mesmo';
  const min = Math.floor(seg / 60);
  return 'há ' + min + (min === 1 ? ' minuto' : ' minutos');
}

function tipoBadge(p){
  const levar = p.tipo === 'levar';
  return '<div style="display:inline-block;margin-top:6px;padding:7px 16px;border-radius:20px;' +
    'font-size:18px;font-weight:bold;color:#fff;background:' + (levar ? '#e67e22' : '#27ae60') + '">' +
    (levar ? '🛍️ PARA LEVAR' : '🍽️ NO LOCAL') + '</div>';
}

// Soma as quantidades de cada item em todos os pedidos pendentes,
// pra equipe separar/preparar tudo de uma vez. Ordenado da maior
// quantidade pra menor; some da soma quando o pedido fica pronto.
function desenharTotais(pendentes){
  const soma = {};
  let totalPratos = 0;
  pendentes.forEach(p => {
    totalPratos += (p.pratos || 1);
    p.itens.forEach(i => { soma[i.nome] = (soma[i.nome] || 0) + i.qtd; });
  });
  const linhas = Object.keys(soma)
    .sort((a, b) => soma[b] - soma[a])
    .map(nome => '<div class="total-item"><span>' + nome + '</span><b>' + soma[nome] + 'x</b></div>')
    .join('');
  document.getElementById('totais-conteudo').innerHTML = pendentes.length
    ? '<div class="totais-grade">' + linhas + '</div>' +
      '<div class="total-pratos">🍽️ Total de pratos pendentes: <b>' + totalPratos + '</b></div>'
    : '<div class="totais-vazio">Nada pra separar agora 🎉</div>';
}

async function atualizar(){
  try{
    const r = await fetch('/api/pedidos');
    const dados = await r.json();
    // Sequência de chegada: Pedido 1 = primeiro que chegou
    const pendentes = dados.pedidos.filter(p => estadoDe(p) === 'pendente')
                                    .sort((a, b) => a.numero - b.numero);
    const aguardando = dados.pedidos.filter(p => estadoDe(p) === 'pronto-buscar')
                                     .sort((a, b) => a.numero - b.numero);
    const prontos = dados.pedidos.filter(p => estadoDe(p) === 'concluido')
                                  .slice(-8).reverse();

    const maiorAgora = dados.pedidos.reduce((m,p) => Math.max(m, p.numero), 0);
    if (maiorNumeroVisto > 0 && maiorAgora > maiorNumeroVisto) apitar();
    maiorNumeroVisto = Math.max(maiorNumeroVisto, maiorAgora);

    // Alerta do arroz: apita quando o churrasqueiro confirma um pedido
    // que ainda está pendente aqui (não apita na abertura da tela).
    const comChurrascoPronto = pendentes.filter(p => p.churrascoFeito &&
      p.itens.some(i => i.categoria === dados.categoriaChurrasco));
    if (!primeiraAtualizacao &&
        comChurrascoPronto.some(p => !churrascoAvisados.has(p.numero))) apitar();
    primeiraAtualizacao = false;
    churrascoAvisados = new Set(comChurrascoPronto.map(p => p.numero));

    document.getElementById('contador').textContent =
      pendentes.length + (pendentes.length === 1 ? ' pendente' : ' pendentes');
    document.getElementById('vazio').style.display = pendentes.length ? 'none' : 'block';
    desenharTotais(pendentes);

    document.getElementById('pendentes').innerHTML = pendentes.map((p, idx) => {
      const atrasado = p.esperaSeg > 900; // mais de 15 min
      const novo = p.esperaSeg < 20;
      const itens = p.itens.map(i => '<li><b>' + i.qtd + 'x</b> ' + i.nome + '</li>').join('');
      const obs = p.obs ? '<div class="obs">📝 ' + p.obs + '</div>' : '';
      // Alerta bem visível quando o churrasqueiro confirma as carnes:
      // é a hora de a cozinha preparar o arroz e montar o prato.
      const temChurrasco = p.itens.some(i => i.categoria === dados.categoriaChurrasco);
      const alerta = (temChurrasco && p.churrascoFeito)
        ? '<div class="alerta-arroz">🔥 Churrasco pronto — pode preparar o arroz!</div>' : '';
      return '<div class="pedido' + (atrasado ? ' atrasado' : '') + (novo ? ' novo' : '') +
        (alerta ? ' com-alerta' : '') + '">' +
        '<div class="cabeca"><span class="posicao">' + (idx + 1) + 'º</span>' +
        '<div><div class="sequencia">Pedido ' + (idx + 1) + '</div>' +
        '<div class="mesa">Mesa ' + p.mesa + ' — ' +
        (p.pratos || 1) + ((p.pratos || 1) === 1 ? ' prato' : ' pratos') + '</div>' +
        tipoBadge(p) + '</div>' +
        '<span class="numero">nº ' + p.numero + '</span></div>' +
        '<div class="tempo">⏱️ ' + tempoTexto(p.esperaSeg) + '</div>' +
        '<ul>' + itens + '</ul>' + obs + alerta +
        '<button class="pronto" onclick="marcarProntoBuscar(' + p.numero + ')">✅ Pronto — pode vir buscar</button></div>';
    }).join('');

    document.getElementById('aguardando').innerHTML = aguardando.length
      ? aguardando.map(p =>
          '<div class="pronto-item">🔔 Pedido nº ' + p.numero + ' — Mesa ' + p.mesa +
          ' (' + (p.pratos || 1) + ((p.pratos || 1) === 1 ? ' prato' : ' pratos') +
          '): aguardando o garçom retirar</div>'
        ).join('')
      : '<div class="pronto-item">Nenhum pedido aguardando retirada.</div>';

    document.getElementById('prontos').innerHTML = prontos.map(p =>
      '<div class="pronto-item">✔ Pedido nº ' + p.numero + ' — Mesa ' + p.mesa +
      ' (' + (p.pratos || 1) + ((p.pratos || 1) === 1 ? ' prato' : ' pratos') + '): ' +
      p.itens.map(i => i.qtd + 'x ' + i.nome).join(', ') + '</div>'
    ).join('');
  }catch(e){ /* sem conexão momentânea: tenta de novo no próximo ciclo */ }
}

// Cozinha terminou: o pedido sai da fila daqui e aparece na tela do
// garçom em "🔔 Prontos pra buscar", pra ele vir retirar.
async function marcarProntoBuscar(numero){
  try{
    await fetch('/api/pedido/pronto-buscar', {
      method: 'POST',
      headers: {'Content-Type': 'application/json'},
      body: JSON.stringify({numero: numero})
    });
    atualizar();
  }catch(e){ alert('Não consegui marcar. Confira a conexão.'); }
}

atualizar();
setInterval(atualizar, 3000);
</script>
</body>
</html>
)HTML";

// Tela do churrasco: INDIVIDUALIZADA POR MESA — um cartão por mesa
// (pedido pendente com carne da categoria CATEGORIA_CHURRASCO), na
// ordem de chegada, um embaixo do outro, com a quantidade de
// pratos e TODOS os itens do pedido listados (só leitura): carnes
// em destaque e o restante (acompanhamentos, bebidas etc.) também
// visível. Um botão
// só por cartão, "✔ Despachar pra cozinha": ficou pronto o
// churrasco daquela mesa, o churrasqueiro clica, o cartão sai da
// tela dele e a cozinha recebe o alerta "🔥 Churrasco pronto —
// pode preparar o arroz!" (com apito), sabendo que é pra montar
// aquele pedido; ele continua pendente lá até ela chamar o garçom.
const char PAGINA_CHURRASCO[] PROGMEM = R"HTML(
<!DOCTYPE html>
<html lang="pt-BR">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Churrasco — Fila da brasa</title>
<style>
  *{box-sizing:border-box;margin:0;padding:0}
  body{font-family:Arial,Helvetica,sans-serif;background:#1e1e24;color:#f5f5f5;padding:18px}
  header{display:flex;justify-content:space-between;align-items:center;margin-bottom:18px;flex-wrap:wrap;gap:10px}
  h1{font-size:30px}
  .contador{background:#c0392b;color:#fff;padding:8px 18px;border-radius:30px;font-size:19px;font-weight:bold}
  .lista{display:flex;flex-direction:column;gap:16px}
  .mesa-cartao{background:#fff;color:#222;border-radius:14px;padding:16px 18px;border-top:10px solid #e67e22}
  .mesa-cartao.atrasado{border-top-color:#e74c3c}
  .mesa-cartao.novo{animation:piscar 1s ease-in-out 6}
  @keyframes piscar{50%{background:#fff3cd}}
  .cabeca{display:flex;align-items:center;gap:14px;margin-bottom:6px}
  .posicao{background:#c0392b;color:#fff;font-size:22px;font-weight:bold;border-radius:50%;width:50px;height:50px;display:flex;align-items:center;justify-content:center;flex-shrink:0}
  .mesa-nome{font-size:32px;font-weight:bold;line-height:1.1}
  .mesa-sub{font-size:15px;color:#666}
  .mesa-sub .tempo{font-weight:bold;color:#27ae60}
  .atrasado .mesa-sub .tempo{color:#e74c3c}
  .obs{background:#fff3cd;border:1px solid #f0d9a0;border-radius:8px;padding:8px 10px;font-size:16px;margin:8px 0}
  .itens{display:flex;flex-direction:column;gap:8px;margin-top:10px}
  .grupo-titulo{font-size:18px;font-weight:bold;margin-top:16px}
  .grupo-titulo.brasa{color:#c0392b}
  .grupo-titulo.restante{color:#666}
  .item-linha{display:flex;align-items:center;gap:12px;background:#fdf2e9;border:2px solid #f0d9b5;border-radius:10px;padding:12px 14px}
  .item-linha .qtd{font-size:24px;font-weight:bold;color:#e67e22;white-space:nowrap}
  .item-linha .carne{font-size:24px;font-weight:bold;color:#c0392b}
  .item-linha.outro{background:#fafafa;border:1px solid #ddd;padding:9px 14px}
  .item-linha.outro .qtd{font-size:20px;color:#666}
  .item-linha .outro-nome{font-size:20px;color:#333}
  .item-linha .categoria{font-size:14px;font-weight:bold;color:#999}
  .botao-despachar{width:100%;margin-top:14px;background:#27ae60;color:#fff;border:none;padding:18px;border-radius:12px;font-size:22px;font-weight:bold;cursor:pointer}
  .botao-despachar:active{background:#1e8449;transform:scale(.995)}
  .vazio{text-align:center;padding:70px 20px;font-size:24px;color:#aaa}
  h2.feitos-titulo{margin:34px 0 12px;color:#aaa;font-size:20px}
  .feito-item{background:#2a2a33;border-radius:10px;padding:12px 16px;margin-bottom:8px;color:#bbb;font-size:16px}
  .aviso-som{font-size:14px;color:#aaa}
  .totais{background:#2a2a33;border:2px solid #c0392b;border-radius:14px;padding:16px 18px;margin:14px 0 20px}
  .totais h2{font-size:21px;margin-bottom:12px;color:#ff9d8a}
  .totais-grade{display:grid;grid-template-columns:repeat(auto-fill,minmax(230px,1fr));gap:8px 22px}
  .total-item{display:flex;justify-content:space-between;align-items:baseline;gap:10px;font-size:19px;padding:6px 0;border-bottom:1px dashed #444}
  .total-item b{font-size:27px;color:#ff9d8a;white-space:nowrap}
  .totais-vazio{color:#aaa;font-size:17px}
  .aviso-cozinha{display:none;position:fixed;left:16px;right:16px;bottom:16px;background:#27ae60;color:#fff;font-size:21px;font-weight:bold;text-align:center;padding:18px;border-radius:14px;box-shadow:0 6px 24px rgba(0,0,0,.5);z-index:10}
  @media (max-width:560px){
    .mesa-nome{font-size:26px}
    .item-linha .carne,.item-linha .qtd{font-size:20px}
    .botao-despachar{font-size:19px;padding:16px}
    .posicao{width:42px;height:42px;font-size:19px}
  }
  .ativar-som-overlay{position:fixed;inset:0;background:rgba(20,12,6,.88);z-index:1000;display:flex;flex-direction:column;align-items:center;justify-content:center;gap:18px;padding:24px;text-align:center}
  .ativar-som-btn{background:#27ae60;color:#fff;border:none;border-radius:18px;padding:28px 36px;font-size:28px;font-weight:bold;cursor:pointer;box-shadow:0 8px 30px rgba(0,0,0,.45);animation:pulsar-som 1.2s ease-in-out infinite;max-width:92vw}
  .ativar-som-btn:active{background:#1e8449}
  @keyframes pulsar-som{50%{transform:scale(1.05)}}
  .ativar-som-overlay p{color:#fff;font-size:18px;max-width:480px}
</style>
</head>
<body>
<!-- O navegador bloqueia som automático: este botão libera o bip -->
<div class="ativar-som-overlay" id="ativar-som">
  <button class="ativar-som-btn" onclick="document.getElementById('ativar-som').style.display='none';if(window.ativarSom)ativarSom();">🔊 Toque aqui para ativar o som</button>
  <p>Assim o bip toca quando chegar pedido novo com carne.</p>
</div>
<header>
  <h1>🔥 Churrasco — Fila da brasa</h1>
  <div class="contador" id="contador">0 mesas na fila</div>
</header>
<p class="aviso-som">Um cartão por mesa, por ordem de chegada, com o pedido completo: as carnes em destaque na brasa e o restante do pedido logo abaixo. Ficou pronto o churrasco da mesa? Clica no botão "✔ Despachar pra cozinha" do cartão — ele sai da tela e a cozinha é avisada pra montar o pedido.</p>
<div class="totais">
  <h2>🥩 Soma pra separar (carnes que ainda faltam)</h2>
  <div id="totais-conteudo"></div>
</div>
<div class="lista" id="fila"></div>
<div class="vazio" id="vazio" style="display:none">Nenhum churrasco na fila 🎉 Brasa livre!</div>
<h2 class="feitos-titulo">Mesas completas recentes (cozinha já avisada)</h2>
<div id="feitos"></div>
<div class="aviso-cozinha" id="aviso-cozinha"></div>

<script>
let maiorNumeroVisto = 0;
let despachando = false;   // trava clique duplo enquanto confirma
let avisoTimer = null;
// --- Som (bip) ---
// O navegador só libera áudio depois que a pessoa toca na tela.
// Por isso a tela abre com o botão grande "Toque aqui para ativar
// o som": o primeiro toque cria/retoma o AudioContext, toca um
// bip de teste e o botão some. Depois disso, os bips de pedido
// novo/alerta tocam sozinhos.
let audioCtx = null;
let somAtivado = false;

function ativarSom(){
  // Fecha a tela primeiro: se o navegador bloquear o audio
  // (acesso por http no IP da rede), a tela nunca fica travada.
  const overlay = document.getElementById('ativar-som');
  if (overlay) overlay.style.display = 'none';
  try{
    if (!audioCtx) audioCtx = new (window.AudioContext || window.webkitAudioContext)();
    if (audioCtx.state === 'suspended') audioCtx.resume();
    somAtivado = true;
    apitar();  // bip de teste: a pessoa ouve que o som liberou
  }catch(e){ /* sem bip neste aparelho; o resto funciona normal */ }
}

// Se o navegador suspender o áudio (tela apagada, troca de aba),
// qualquer toque seguinte retoma o contexto.
document.addEventListener('click', () => {
  // Se a tela de som foi fechada antes do script carregar, o
  // primeiro toque em qualquer lugar ainda libera o bip.
  try{
    if (!audioCtx) audioCtx = new (window.AudioContext || window.webkitAudioContext)();
    if (audioCtx.state === 'suspended') audioCtx.resume();
    somAtivado = true;
  }catch(e){}
});

function apitar(){
  if (!audioCtx) return;
  if (audioCtx.state === 'suspended') audioCtx.resume();
  [0, 0.25, 0.5].forEach(atraso => {
    const osc = audioCtx.createOscillator();
    const ganho = audioCtx.createGain();
    osc.frequency.value = 880;
    osc.connect(ganho); ganho.connect(audioCtx.destination);
    const t = audioCtx.currentTime + atraso;
    ganho.gain.setValueAtTime(0.25, t);
    ganho.gain.exponentialRampToValueAtTime(0.001, t + 0.2);
    osc.start(t); osc.stop(t + 0.22);
  });
}

function tempoTexto(seg){
  if (seg < 60) return 'agora mesmo';
  const min = Math.floor(seg / 60);
  return 'há ' + min + (min === 1 ? ' minuto' : ' minutos');
}

function tipoBadge(p){
  const levar = p.tipo === 'levar';
  return '<div style="display:inline-block;margin-top:6px;padding:7px 16px;border-radius:20px;' +
    'font-size:18px;font-weight:bold;color:#fff;background:' + (levar ? '#e67e22' : '#27ae60') + '">' +
    (levar ? '🛍️ PARA LEVAR' : '🍽️ NO LOCAL') + '</div>';
}

function itensChurrasco(p, categoria){
  return p.itens.filter(i => i.categoria === categoria);
}

function escHtml(s){
  return String(s == null ? '' : s).replace(/[&<>"']/g, c =>
    ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
}

// Cartões individualizados por mesa: um cartão por pedido pendente
// que ainda tem churrasco pra despachar, na ordem de chegada. O
// cartão mostra o pedido COMPLETO (só leitura): as carnes que
// faltam em destaque e todos os demais itens também. Cada cartão
// tem UM botão só: "✔ Despachar pra cozinha".
function montarCartoes(pedidos, categoria){
  const cartoes = [];
  pedidos
    .filter(p => (p.estado || (p.pronto ? 'concluido' : 'pendente')) === 'pendente'
                 && !p.churrascoFeito)
    .sort((a, b) => a.numero - b.numero)
    .forEach(p => {
      const itens = itensChurrasco(p, categoria)
        .map(item => ({nome: item.nome, falta: item.qtd - (item.despachado || 0)}))
        .filter(i => i.falta > 0);
      if (itens.length) cartoes.push({pedido: p, itens: itens, todos: p.itens});
    });
  return cartoes;
}

// Soma de cada carne que ainda falta em todas as mesas, pra separar
// as peças de uma vez. Diminui quando uma mesa é despachada.
function desenharTotais(cartoes){
  const soma = {};
  cartoes.forEach(c => c.itens.forEach(i => {
    soma[i.nome] = (soma[i.nome] || 0) + i.falta;
  }));
  const html = Object.keys(soma)
    .sort((a, b) => soma[b] - soma[a])
    .map(nome => '<div class="total-item"><span>' + nome + '</span><b>' + soma[nome] + 'x</b></div>')
    .join('');
  document.getElementById('totais-conteudo').innerHTML = cartoes.length
    ? '<div class="totais-grade">' + html + '</div>'
    : '<div class="totais-vazio">Nada pra separar agora 🎉</div>';
}

function mostrarAviso(texto){
  const el = document.getElementById('aviso-cozinha');
  el.textContent = texto;
  el.style.display = 'block';
  clearTimeout(avisoTimer);
  avisoTimer = setTimeout(() => { el.style.display = 'none'; }, 6000);
}

async function atualizar(){
  try{
    const r = await fetch('/api/pedidos');
    const dados = await r.json();
    const categoria = dados.categoriaChurrasco;
    const cartoes = montarCartoes(dados.pedidos, categoria);
    const feitos = dados.pedidos.filter(p => p.churrascoFeito).slice(-8).reverse();

    // Apita só quando entra pedido novo COM item de churrasco
    const maiorAgora = dados.pedidos
      .filter(p => itensChurrasco(p, categoria).length > 0)
      .reduce((m,p) => Math.max(m, p.numero), 0);
    if (maiorNumeroVisto > 0 && maiorAgora > maiorNumeroVisto) apitar();
    maiorNumeroVisto = Math.max(maiorNumeroVisto, maiorAgora);

    const totalCarnes = cartoes.reduce((t, c) =>
      t + c.itens.reduce((s, i) => s + i.falta, 0), 0);
    document.getElementById('contador').textContent =
      cartoes.length + (cartoes.length === 1 ? ' mesa' : ' mesas') +
      ' · ' + totalCarnes + (totalCarnes === 1 ? ' carne' : ' carnes');
    document.getElementById('vazio').style.display = cartoes.length ? 'none' : 'block';
    desenharTotais(cartoes);

    document.getElementById('fila').innerHTML = cartoes.map((c, idx) => {
      const p = c.pedido;
      const atrasado = p.esperaSeg > 900; // mais de 15 min
      const novo = p.esperaSeg < 20;
      const obs = p.obs ? '<div class="obs">📝 ' + escHtml(p.obs) + '</div>' : '';
      const carnes = c.itens.map(i =>
        '<div class="item-linha"><span class="qtd">' + i.falta + 'x</span>' +
        '<span class="carne">' + escHtml(i.nome) + '</span></div>'
      ).join('');
      const restantes = c.todos.filter(i => i.categoria !== categoria);
      const outros = restantes.map(i =>
        '<div class="item-linha outro"><span class="qtd">' + i.qtd + 'x</span>' +
        '<span class="outro-nome">' + escHtml(i.nome) + '</span>' +
        (i.categoria ? '<span class="categoria">(' + escHtml(i.categoria) + ')</span>' : '') +
        '</div>'
      ).join('');
      const itens = '<div class="grupo-titulo brasa">🔥 Na brasa</div>' +
        '<div class="itens">' + carnes + '</div>' +
        (restantes.length
          ? '<div class="grupo-titulo restante">📋 Restante do pedido</div>' +
            '<div class="itens">' + outros + '</div>'
          : '');
      return '<div class="mesa-cartao' + (atrasado ? ' atrasado' : '') + (novo ? ' novo' : '') + '">' +
        '<div class="cabeca"><span class="posicao">' + (idx + 1) + 'º</span>' +
        '<div><div class="mesa-nome">Mesa ' + p.mesa + '</div>' +
        '<div class="mesa-sub">🍽️ ' + p.pratos + (p.pratos === 1 ? ' prato' : ' pratos') + '</div>' + tipoBadge(p) +
        '<div class="mesa-sub">' +
        ' · <span class="tempo">⏱️ ' + tempoTexto(p.esperaSeg) +
        '</span> · Pedido nº ' + p.numero + '</div></div></div>' +
        obs + itens +
        '<button class="botao-despachar" onclick="despacharMesa(' + p.numero + ')">✔ Despachar pra cozinha</button></div>';
    }).join('');

    document.getElementById('feitos').innerHTML = feitos.map(p =>
      '<div class="feito-item">🔥 Mesa ' + p.mesa + ' · 🍽️ ' + p.pratos +
      (p.pratos === 1 ? ' prato' : ' pratos') + ' (pedido nº ' + p.numero + '): ' +
      p.itens.map(i => i.qtd + 'x ' + escHtml(i.nome)).join(', ') +
      ' — cozinha avisada</div>'
    ).join('');
  }catch(e){ /* sem conexão momentânea: tenta de novo no próximo ciclo */ }
}

// Um botão só por mesa: o churrasco daquela mesa ficou pronto, o
// churrasqueiro despacha e o cartão sai da tela dele. O servidor
// marca churrascoFeito e a cozinha recebe o alerta "pode preparar
// o arroz" — aqui aparece o aviso verde. O pedido continua
// pendente na cozinha até ela chamar o garçom pra buscar.
async function despacharMesa(numero){
  if (despachando) return;
  despachando = true;
  try{
    const r = await fetch('/api/pedido/churrasco-feito', {
      method: 'POST',
      headers: {'Content-Type': 'application/json'},
      body: JSON.stringify({numero: numero})
    });
    const resp = await r.json();
    if (resp.churrascoFeito)
      mostrarAviso('🔥 Mesa ' + resp.mesa + ' despachada — cozinha avisada: pode preparar o arroz!');
    await atualizar();
  }catch(e){ alert('Não consegui despachar. Confira a conexão.'); }
  despachando = false;
}

atualizar();
setInterval(atualizar, 3000);
</script>
</body>
</html>
)HTML";

const char PAGINA_ADMIN[] PROGMEM = R"HTML(
<!DOCTYPE html>
<html lang="pt-BR">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Admin — Cardápio</title>
<style>
  *{box-sizing:border-box;margin:0;padding:0}
  body{font-family:Arial,Helvetica,sans-serif;background:#f6f1ea;color:#3a2a1a;padding:18px;max-width:900px;margin:0 auto}
  h1{color:#8b2500;margin-bottom:6px}
  p.ajuda{color:#776;margin-bottom:18px}
  table{width:100%;border-collapse:collapse;background:#fff;border-radius:12px;overflow:hidden;box-shadow:0 2px 8px rgba(0,0,0,.08)}
  th{background:#8b2500;color:#fff;padding:10px;text-align:left;font-size:14px}
  td{padding:8px;border-bottom:1px solid #eee}
  input[type=text],input[type=number]{width:100%;padding:9px;border:1px solid #ddd;border-radius:7px;font-size:15px}
  input[type=checkbox]{width:22px;height:22px}
  .remover{background:#e74c3c;color:#fff;border:none;border-radius:7px;padding:9px 12px;cursor:pointer}
  .acoes{display:flex;gap:12px;margin-top:18px;flex-wrap:wrap}
  .adicionar{padding:14px 22px;border:none;border-radius:10px;background:#e67e22;color:#fff;font-size:16px;font-weight:bold;cursor:pointer}
  .salvar{padding:14px 30px;border:none;border-radius:10px;background:#27ae60;color:#fff;font-size:16px;font-weight:bold;cursor:pointer}
  .relatorio{padding:14px 24px;border-radius:10px;background:#3f4a63;color:#fff;font-size:16px;font-weight:bold;text-decoration:none}
  .zerar{padding:14px 24px;border:none;border-radius:10px;background:#c0392b;color:#fff;font-size:16px;font-weight:bold;cursor:pointer}
  .contagem{background:#fff;border-radius:12px;padding:16px;box-shadow:0 2px 8px rgba(0,0,0,.08);margin-top:26px}
  .contagem h2{color:#8b2500;margin-bottom:8px}
  .contagem p{margin-bottom:14px;line-height:1.4}
  #msg{margin-top:14px;font-weight:bold;color:#27ae60}
</style>
</head>
<body>
<h1>⚙️ Administração do cardápio</h1>
<p class="ajuda">Edite os itens e clique em <b>Salvar cardápio</b>. As mudanças valem na hora para os garçons e ficam salvas mesmo se faltar energia. Desmarque "Disponível" para esconder um item sem apagar.</p>
<table>
  <thead><tr><th>Nome do item</th><th style="width:110px">Preço (R$)</th><th style="width:150px">Categoria</th><th style="width:90px">Disponível</th><th style="width:60px"></th></tr></thead>
  <tbody id="linhas"></tbody>
</table>
<div class="acoes">
  <button class="adicionar" onclick="adicionar()">+ Adicionar item</button>
  <button class="salvar" onclick="salvar()">💾 Salvar cardápio</button>
  <a class="relatorio" href="/relatorio">📊 Relatório do dia</a>
</div>
<div class="contagem">
  <h2>🔢 Contagem de pedidos</h2>
  <p id="contagem-info">Carregando a contagem atual...</p>
  <button class="zerar" onclick="zerarContagem()">🔢 Zerar contagem de pedidos</button>
</div>
<p id="msg"></p>

<script>
let itens = [];

async function carregar(){
  const r = await fetch('/api/cardapio');
  const dados = await r.json();
  itens = dados.itens;
  desenhar();
}

function desenhar(){
  document.getElementById('linhas').innerHTML = itens.map((item, i) =>
    '<tr>' +
    '<td><input type="text" value="' + item.nome.replace(/"/g,'&quot;') + '" onchange="itens[' + i + '].nome=this.value"></td>' +
    '<td><input type="number" step="0.50" min="0" value="' + item.preco + '" onchange="itens[' + i + '].preco=parseFloat(this.value)||0"></td>' +
    '<td><input type="text" value="' + item.categoria.replace(/"/g,'&quot;') + '" onchange="itens[' + i + '].categoria=this.value"></td>' +
    '<td style="text-align:center"><input type="checkbox" ' + (item.disponivel ? 'checked' : '') + ' onchange="itens[' + i + '].disponivel=this.checked"></td>' +
    '<td><button class="remover" onclick="remover(' + i + ')">✖</button></td>' +
    '</tr>'
  ).join('');
}

function adicionar(){
  itens.push({nome:'Novo item', preco:10.00, categoria:'Pratos', disponivel:true});
  desenhar();
}

function remover(i){
  if (confirm('Remover "' + itens[i].nome + '" do cardápio?')){
    itens.splice(i, 1);
    desenhar();
  }
}

async function salvar(){
  const msg = document.getElementById('msg');
  try{
    const r = await fetch('/api/cardapio', {
      method: 'POST',
      headers: {'Content-Type': 'application/json'},
      body: JSON.stringify({itens: itens})
    });
    if (!r.ok) throw new Error();
    msg.textContent = '✅ Cardápio salvo com sucesso!';
  }catch(e){
    msg.style.color = '#e74c3c';
    msg.textContent = 'Erro ao salvar. Confira a conexão e tente de novo.';
  }
  setTimeout(() => msg.textContent = '', 4000);
}

async function carregarContagem(){
  try{
    const r = await fetch('/api/pedidos');
    const dados = await r.json();
    const abertos = dados.pedidos.filter(p => p.estado !== 'concluido').length;
    document.getElementById('contagem-info').innerHTML =
      'O próximo pedido criado será o <b>Pedido nº ' + dados.proximoNumero + '</b>.' +
      (abertos ? ' Há <b>' + abertos + ' pedido(s) aberto(s)</b> agora — pra zerar, conclua todos primeiro.' : '');
  }catch(e){
    document.getElementById('contagem-info').textContent = 'Não consegui ler a contagem atual.';
  }
}

async function zerarContagem(){
  const msg = document.getElementById('msg');
  if (!confirm('Zerar a contagem de pedidos?\n\n' +
    'O próximo pedido criado será o Pedido nº 1, depois 2, 3...\n' +
    'Os pedidos já concluídos continuam no relatório e na impressão com os números antigos — nada é apagado.\n' +
    'Se houver pedido aberto, a zeragem é bloqueada.')) return;
  try{
    const r = await fetch('/api/admin/zerar-contagem', {method: 'POST'});
    const dados = await r.json();
    if (!r.ok){
      msg.style.color = '#e74c3c';
      msg.textContent = dados.erro || 'Não deu pra zerar agora.';
    }else{
      msg.style.color = '#27ae60';
      msg.textContent = '✅ Contagem zerada! O próximo pedido será o Pedido nº 1.';
    }
  }catch(e){
    msg.style.color = '#e74c3c';
    msg.textContent = 'Erro ao zerar. Confira a conexão e tente de novo.';
  }
  carregarContagem();
  setTimeout(() => msg.textContent = '', 6000);
}

carregar();
carregarContagem();
</script>
</body>
</html>
)HTML";

// Tela da IMPRESSORA (rota "/impressora"): fica aberta num computador
// ligado à impressora térmica (58 ou 80mm). Quando chega pedido novo,
// imprime o ticket sozinha (window.print com papel estreito). Pra
// imprimir SEM a janela de confirmação do navegador, abra o Chrome
// em modo quiosque de impressão (--kiosk-printing) — passo a passo
// no README. Tem botão "Reimprimir" em cada pedido e chave pra
// ligar/desligar a impressão automática, excluir um ticket da
// fila ("Excluir da fila") ou limpar todas as pendentes.
const char PAGINA_IMPRESSORA[] PROGMEM = R"HTML(
<!DOCTYPE html>
<html lang="pt-BR">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Impressora — Pedidos</title>
<style>
  *{box-sizing:border-box;margin:0;padding:0}
  body{font-family:Arial,Helvetica,sans-serif;background:#f6f1ea;color:#3a2a1a;padding:18px;max-width:760px;margin:0 auto}
  h1{color:#8b2500;margin-bottom:6px}
  p.ajuda{color:#776;margin-bottom:16px;line-height:1.4}
  .controles{background:#fff;border-radius:12px;padding:16px;box-shadow:0 2px 8px rgba(0,0,0,.08);display:flex;gap:18px;flex-wrap:wrap;align-items:center;margin-bottom:16px}
  .controles label{font-weight:bold;display:flex;align-items:center;gap:8px;cursor:pointer}
  .controles input[type=checkbox]{width:24px;height:24px}
  .controles select{padding:9px;border:1px solid #ddd;border-radius:8px;font-size:16px}
  #status{font-weight:bold;color:#1e8449}
  .pedido{background:#fff;border-radius:12px;padding:14px 16px;margin-bottom:10px;box-shadow:0 2px 8px rgba(0,0,0,.06);display:flex;justify-content:space-between;align-items:center;gap:12px}
  .pedido .cab{font-size:19px;font-weight:bold;color:#8b2500}
  .pedido .det{font-size:14px;color:#666;margin-top:3px}
  .selo-impresso{font-size:13px;font-weight:bold;color:#1e8449}
  .selo-aguardando{font-size:13px;font-weight:bold;color:#c65d00}
  .reimprimir{padding:13px 20px;border:none;border-radius:10px;background:#e67e22;color:#fff;font-size:16px;font-weight:bold;cursor:pointer;flex-shrink:0}
  .reimprimir:active{background:#c65d00}
  .excluir-fila{padding:13px 16px;border:none;border-radius:10px;background:#c0392b;color:#fff;font-size:15px;font-weight:bold;cursor:pointer;flex-shrink:0}
  .excluir-fila:active{background:#922b21}
  .selo-excluido{font-size:13px;font-weight:bold;color:#922b21}
  .acoes-pedido{display:flex;gap:8px;flex-wrap:wrap;justify-content:flex-end}
  /* Área do ticket: só aparece no papel */
  #ticket{display:none}
  @media print{
    body{background:#fff;padding:0;max-width:none}
    .nao-imprimir{display:none !important}
    #ticket{display:block;font-family:'Courier New',monospace;color:#000}
    #ticket .centro{text-align:center}
    #ticket .grande{font-size:22px;font-weight:bold}
    #ticket .medio{font-size:17px;font-weight:bold}
    #ticket .linha{border-top:1px dashed #000;margin:7px 0}
    #ticket .item{display:flex;justify-content:space-between;font-size:15px;margin:3px 0}
    #ticket .obs{font-size:15px;font-weight:bold;margin:6px 0}
    #ticket .total{display:flex;justify-content:space-between;font-size:18px;font-weight:bold}
  }
</style>
<style id="papel">@page{size:80mm auto;margin:2mm}</style>
</head>
<body>
<div class="nao-imprimir">
  <h1>🖨️ Impressora de pedidos</h1>
  <p class="ajuda">Deixe esta tela aberta no computador ligado à impressora térmica. Pedido novo imprime sozinho. Pra imprimir sem a janela de confirmação, abra o Chrome em modo quiosque de impressão (passo a passo no guia do sistema).</p>
  <div class="controles">
    <label><input type="checkbox" id="auto" checked onchange="mudouAuto()"> Imprimir automaticamente</label>
    <label>Papel:
      <select id="largura" onchange="mudouLargura()">
        <option value="80" selected>80mm</option>
        <option value="58">58mm</option>
      </select>
    </label>
    <span id="status"></span>
    <button class="excluir-fila" id="limpar-fila" onclick="limparFila()">🗑️ Limpar fila</button>
  </div>
  <div id="lista"><p>Carregando pedidos...</p></div>
</div>
<div id="ticket"></div>

<script>
let pedidos = [];
let filaImpressao = [];   // números aguardando imprimir
let imprimindo = false;
let autoLigado = true;

function reais(v){ return 'R$ ' + (v||0).toFixed(2).replace('.', ','); }
function esc(t){ const d = document.createElement('div'); d.textContent = t || ''; return d.innerHTML; }
function totalPedido(p){ return p.itens.reduce((s,i) => s + i.qtd * (i.preco||0), 0); }

function mudouAuto(){
  autoLigado = document.getElementById('auto').checked;
  document.getElementById('status').textContent =
    autoLigado ? 'Automática ligada' : 'Automática desligada';
  if (autoLigado) enfileirarPendentes();
}
function mudouLargura(){
  const mm = document.getElementById('largura').value;
  document.getElementById('papel').textContent =
    '@page{size:' + mm + 'mm auto;margin:2mm}';
}

function montarTicket(p){
  let html = '<div class="centro grande">RESTAURANTE</div>' +
    '<div class="centro medio">PEDIDO Nº ' + p.numero + '</div>' +
    '<div class="linha"></div>' +
    '<div class="medio">MESA ' + p.mesa + ' — ' + (p.pratos||1) +
      ((p.pratos||1) === 1 ? ' prato' : ' pratos') + '</div>' +
    '<div class="centro grande">' +
    (p.tipo === 'levar' ? '*** PARA LEVAR ***' : 'CONSUMIR NO LOCAL') + '</div>';
  if (p.hora) html += '<div>' + esc(p.hora) + '</div>';
  html += '<div class="linha"></div>';
  p.itens.forEach(i => {
    html += '<div class="item"><span>' + i.qtd + 'x ' + esc(i.nome) +
      '</span><span>' + reais(i.qtd * (i.preco||0)) + '</span></div>';
  });
  if (p.obs) html += '<div class="obs">OBS: ' + esc(p.obs) + '</div>';
  html += '<div class="linha"></div>' +
    '<div class="total"><span>TOTAL</span><span>' + reais(totalPedido(p)) + '</span></div>' +
    '<div class="linha"></div>' +
    '<div class="centro">.</div>';
  return html;
}

async function marcarImpresso(numero){
  try{
    await fetch('/api/pedido/impresso', {
      method:'POST', headers:{'Content-Type':'application/json'},
      body: JSON.stringify({numero: numero})
    });
    const p = pedidos.find(x => x.numero === numero);
    if (p) p.impresso = true;
  }catch(e){ /* tenta de novo no próximo ciclo */ }
}

function imprimirProximo(){
  if (imprimindo || !filaImpressao.length) return;
  const numero = filaImpressao.shift();
  const p = pedidos.find(x => x.numero === numero);
  if (!p){ imprimirProximo(); return; }
  imprimindo = true;
  document.getElementById('ticket').innerHTML = montarTicket(p);
  document.getElementById('status').textContent = 'Imprimindo pedido nº ' + numero + '...';
  let terminou = false;
  const fim = async () => {
    if (terminou) return; terminou = true;
    window.removeEventListener('afterprint', fim);
    await marcarImpresso(numero);
    imprimindo = false;
    document.getElementById('status').textContent = autoLigado ? 'Automática ligada' : '';
    desenhar();
    imprimirProximo();
  };
  window.addEventListener('afterprint', fim);
  setTimeout(fim, 4000);   // segurança se o navegador não avisar
  window.print();
}

function reimprimir(numero){
  if (!filaImpressao.includes(numero)) filaImpressao.push(numero);
  imprimirProximo();
}

// Tira o pedido da fila de impressão (sem apagar o pedido: ele
// continua na cozinha e no relatório, só não imprime mais).
async function excluirDaFila(numero){
  if (!confirm('Excluir o pedido nº ' + numero + ' da fila de impressão?\nO pedido continua na cozinha e no relatório, só não imprime.')) return;
  filaImpressao = filaImpressao.filter(n => n !== numero);
  const p = pedidos.find(x => x.numero === numero);
  if (p) p.impressaoExcluida = true;
  desenhar();
  try{
    await fetch('/api/pedido/excluir-impressao', {
      method:'POST', headers:{'Content-Type':'application/json'},
      body: JSON.stringify({numero: numero})
    });
  }catch(e){ /* a próxima atualização confirma o estado */ }
  atualizar();
}

// Limpa todas as impressões pendentes de uma vez (só a fila;
// nenhum pedido é apagado).
async function limparFila(){
  const pendentes = pedidos.filter(p => !p.impresso && !p.impressaoExcluida && p.estado !== 'concluido');
  if (!pendentes.length){ alert('A fila de impressão já está vazia.'); return; }
  if (!confirm('Limpar a fila de impressão?\n' + pendentes.length + ' ticket(s) pendente(s) saem da fila. Os pedidos continuam na cozinha e no relatório, só não imprimem.')) return;
  filaImpressao = [];
  pendentes.forEach(p => { p.impressaoExcluida = true; });
  desenhar();
  try{
    await fetch('/api/pedido/excluir-impressao', {
      method:'POST', headers:{'Content-Type':'application/json'},
      body: JSON.stringify({todos: true})
    });
  }catch(e){ /* a próxima atualização confirma o estado */ }
  atualizar();
}

// Enfileira pedidos ainda não impressos que estão na ativa
// (pendente ou pronto pra buscar). Concluído antigo não reimprime.
function enfileirarPendentes(){
  pedidos
    .filter(p => !p.impresso && !p.impressaoExcluida && p.estado !== 'concluido')
    .sort((a,b) => a.numero - b.numero)
    .forEach(p => { if (!filaImpressao.includes(p.numero)) filaImpressao.push(p.numero); });
  imprimirProximo();
}

function desenhar(){
  const recentes = [...pedidos].sort((a,b) => b.numero - a.numero).slice(0, 30);
  document.getElementById('lista').innerHTML = recentes.length ? recentes.map(p =>
    '<div class="pedido"><div>' +
    '<div class="cab">Pedido nº ' + p.numero + ' — Mesa ' + p.mesa +
      ' (' + (p.pratos||1) + ((p.pratos||1) === 1 ? ' prato' : ' pratos') + ')</div>' +
    '<div class="det">' + p.itens.map(i => i.qtd + 'x ' + esc(i.nome)).join(', ') +
      ' · ' + reais(totalPedido(p)) + (p.hora ? ' · ' + esc(p.hora) : '') + '</div>' +
    '<div class="' + (p.impressaoExcluida ? 'selo-excluido' : (p.impresso ? 'selo-impresso' : 'selo-aguardando')) + '">' +
      (p.impressaoExcluida ? '🚫 fora da fila de impressão' : (p.impresso ? '✔ já impresso' : '⏳ aguardando impressão')) + '</div></div>' +
    '<div class="acoes-pedido">' +
    '<button class="reimprimir" onclick="reimprimir(' + p.numero + ')">🖨️ Reimprimir</button>' +
    ((!p.impresso && !p.impressaoExcluida)
      ? '<button class="excluir-fila" onclick="excluirDaFila(' + p.numero + ')">🗑️ Excluir da fila</button>' : '') +
    '</div></div>'
  ).join('') : '<p>Nenhum pedido ainda.</p>';
}

async function atualizar(){
  try{
    const r = await fetch('/api/pedidos');
    const dados = await r.json();
    pedidos = dados.pedidos;
    desenhar();
    if (autoLigado) enfileirarPendentes();
  }catch(e){ /* sem conexão momentânea: tenta de novo */ }
}

document.getElementById('status').textContent = 'Automática ligada';
atualizar();
setInterval(atualizar, 3000);
</script>
</body>
</html>
)HTML";


// Tela do RELATÓRIO DO DIA (rota "/relatorio", ligada a partir do
// /admin): fechamento do dia com total vendido, nº de pedidos,
// ranking de itens e total por mesa — só pedidos concluídos
// (garçom já retirou), pelos preços gravados no momento do pedido.
// Botões: imprimir (layout limpo), salvar CSV e "Fechar o dia"
// (apaga os concluídos depois de salvar, sem tocar nos pendentes).
const char PAGINA_RELATORIO[] PROGMEM = R"HTML(
<!DOCTYPE html>
<html lang="pt-BR">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>Relatório do dia</title>
<style>
  *{box-sizing:border-box;margin:0;padding:0}
  body{font-family:Arial,Helvetica,sans-serif;background:#f6f1ea;color:#3a2a1a;padding:18px;max-width:900px;margin:0 auto}
  h1{color:#8b2500;margin-bottom:6px}
  p.ajuda{color:#776;margin-bottom:16px;line-height:1.4}
  .aviso{background:#fff3cd;border:2px solid #e6c34a;border-radius:12px;padding:13px 16px;margin-bottom:16px;font-weight:bold}
  .cartoes{display:grid;grid-template-columns:repeat(auto-fit,minmax(180px,1fr));gap:14px;margin-bottom:20px}
  .cartao{background:#fff;border-radius:14px;padding:18px;box-shadow:0 2px 8px rgba(0,0,0,.08);text-align:center}
  .cartao .rotulo{font-size:14px;color:#776;font-weight:bold;text-transform:uppercase}
  .cartao .valor{font-size:32px;font-weight:bold;color:#1e8449;margin-top:6px}
  .cartao .valor.marrom{color:#8b2500}
  h2{color:#8b2500;margin:22px 0 10px}
  table{width:100%;border-collapse:collapse;background:#fff;border-radius:12px;overflow:hidden;box-shadow:0 2px 8px rgba(0,0,0,.08)}
  th{background:#8b2500;color:#fff;padding:10px;text-align:left;font-size:14px}
  td{padding:9px 10px;border-bottom:1px solid #eee}
  td.num,th.num{text-align:right}
  .acoes{display:flex;gap:12px;margin:22px 0;flex-wrap:wrap}
  .acoes button{padding:15px 24px;border:none;border-radius:11px;color:#fff;font-size:16px;font-weight:bold;cursor:pointer}
  .btn-imprimir{background:#3f4a63}
  .btn-salvar{background:#27ae60}
  .btn-fechar{background:#c0392b}
  .btn-voltar{background:#e67e22;text-decoration:none;padding:15px 24px;border-radius:11px;color:#fff;font-size:16px;font-weight:bold}
  #msg{font-weight:bold;color:#1e8449;margin-bottom:14px}
  @media print{
    body{background:#fff;padding:0;max-width:none}
    .nao-imprimir{display:none !important}
    .cartao,table{box-shadow:none;border:1px solid #ccc}
  }
</style>
</head>
<body>
<h1>📊 Relatório do dia</h1>
<p class="ajuda" id="subtitulo">Carregando...</p>
<div class="aviso" id="aviso" style="display:none"></div>
<div id="conteudo"></div>
<div class="acoes nao-imprimir">
  <button class="btn-imprimir" onclick="window.print()">🖨️ Imprimir relatório</button>
  <button class="btn-salvar" onclick="salvarCsv()">💾 Salvar relatório (CSV)</button>
  <button class="btn-fechar" onclick="fecharDia()">🌙 Fechar o dia</button>
  <a class="btn-voltar" href="/admin">← Voltar ao admin</a>
</div>
<p id="msg" class="nao-imprimir"></p>

<script>
let rel = null;

function reais(v){ return 'R$ ' + (v||0).toFixed(2).replace('.', ','); }
function esc(t){ const d = document.createElement('div'); d.textContent = t || ''; return d.innerHTML; }

async function carregar(){
  try{
    const r = await fetch('/api/relatorio');
    rel = await r.json();
    desenhar();
  }catch(e){
    document.getElementById('subtitulo').textContent =
      'Não consegui carregar o relatório. Confira a conexão e recarregue a página.';
  }
}

function desenhar(){
  document.getElementById('subtitulo').textContent = rel.temHora
    ? 'Fechamento de ' + rel.dataHoje + ' — pedidos concluídos (garçom já retirou), pelos preços do momento do pedido.'
    : 'Pedidos concluídos desde a última limpeza (o ESP32 está sem a hora certa — veja o aviso abaixo).';
  const aviso = document.getElementById('aviso');
  if (rel.aviso){ aviso.textContent = '⚠️ ' + rel.aviso; aviso.style.display = 'block'; }
  else aviso.style.display = 'none';

  let html = '<div class="cartoes">' +
    '<div class="cartao"><div class="rotulo">Total vendido</div><div class="valor">' + reais(rel.totalVendido) + '</div></div>' +
    '<div class="cartao"><div class="rotulo">Pedidos</div><div class="valor marrom">' + rel.qtdPedidos + '</div></div>' +
    '<div class="cartao"><div class="rotulo">Ticket médio</div><div class="valor marrom">' + reais(rel.ticketMedio) + '</div></div>' +
    '<div class="cartao"><div class="rotulo">Ainda na ativa</div><div class="valor marrom">' + rel.pendentes + '</div></div>' +
    '</div>';

  html += '<h2>🏆 O que mais vendeu</h2>';
  html += rel.itens.length
    ? '<table><thead><tr><th>Item</th><th class="num">Quantidade</th><th class="num">Total</th></tr></thead><tbody>' +
      rel.itens.map(i => '<tr><td>' + esc(i.nome) + '</td><td class="num">' + i.qtd +
        '</td><td class="num">' + reais(i.total) + '</td></tr>').join('') + '</tbody></table>'
    : '<p>Nenhuma venda concluída ainda.</p>';

  html += '<h2>🪑 Total por mesa</h2>';
  html += rel.mesas.length
    ? '<table><thead><tr><th>Mesa</th><th class="num">Pedidos</th><th class="num">Total</th></tr></thead><tbody>' +
      rel.mesas.map(m => '<tr><td>Mesa ' + m.mesa + '</td><td class="num">' + m.pedidos +
        '</td><td class="num">' + reais(m.total) + '</td></tr>').join('') + '</tbody></table>'
    : '<p>Nenhuma venda concluída ainda.</p>';

  html += '<h2>🧾 Pedidos concluídos</h2>';
  html += rel.pedidos.length
    ? '<table><thead><tr><th>Nº</th><th>Mesa</th><th>Hora</th><th class="num">Pratos</th><th class="num">Total</th></tr></thead><tbody>' +
      rel.pedidos.map(p => '<tr><td>' + p.numero + '</td><td>Mesa ' + p.mesa + '</td><td>' +
        esc(p.hora || '—') + '</td><td class="num">' + p.pratos +
        '</td><td class="num">' + reais(p.total) + '</td></tr>').join('') + '</tbody></table>'
    : '<p>Nenhum pedido concluído ainda.</p>';

  document.getElementById('conteudo').innerHTML = html;
}

function csvNum(v){ return (v||0).toFixed(2).replace('.', ','); }
function csvTexto(t){ return '"' + String(t || '').replace(/"/g, '""') + '"'; }

function salvarCsv(){
  if (!rel) return;
  const linhas = [];
  linhas.push('Relatório do dia;' + (rel.temHora ? rel.dataHoje : 'sem data (sem NTP)'));
  linhas.push('Total vendido;' + csvNum(rel.totalVendido));
  linhas.push('Pedidos;' + rel.qtdPedidos);
  linhas.push('Ticket médio;' + csvNum(rel.ticketMedio));
  linhas.push('');
  linhas.push('Item;Quantidade;Total (R$)');
  rel.itens.forEach(i => linhas.push(csvTexto(i.nome) + ';' + i.qtd + ';' + csvNum(i.total)));
  linhas.push('');
  linhas.push('Mesa;Pedidos;Total (R$)');
  rel.mesas.forEach(m => linhas.push(m.mesa + ';' + m.pedidos + ';' + csvNum(m.total)));
  linhas.push('');
  linhas.push('Pedido;Mesa;Hora;Pratos;Total (R$)');
  rel.pedidos.forEach(p => linhas.push(p.numero + ';' + p.mesa + ';' +
    csvTexto(p.hora || '') + ';' + p.pratos + ';' + csvNum(p.total)));

  const blob = new Blob(['\ufeff' + linhas.join('\r\n')], {type:'text/csv;charset=utf-8'});
  const a = document.createElement('a');
  const hoje = new Date();
  const nome = 'relatorio-' + hoje.getFullYear() + '-' +
    String(hoje.getMonth()+1).padStart(2,'0') + '-' +
    String(hoje.getDate()).padStart(2,'0') + '.csv';
  a.href = URL.createObjectURL(blob);
  a.download = nome;
  a.click();
  URL.revokeObjectURL(a.href);
  document.getElementById('msg').textContent = '💾 Relatório salvo: ' + nome;
}

async function fecharDia(){
  if (!rel) return;
  if (!confirm('Fechar o dia?\n\nIsso APAGA os ' + rel.qtdPedidos +
      ' pedidos concluídos do relatório (total ' + reais(rel.totalVendido) +
      ').\n\nSalve ou imprima o relatório ANTES. Pedidos pendentes não são apagados.'))
    return;
  try{
    const r = await fetch('/api/relatorio/fechar-dia', {method:'POST'});
    const dados = await r.json();
    document.getElementById('msg').textContent =
      '🌙 Dia fechado: ' + dados.removidos + ' pedidos concluídos arquivados/apagados. Amanhã começa do zero.';
    carregar();
  }catch(e){
    document.getElementById('msg').textContent =
      'Erro ao fechar o dia. Confira a conexão e tente de novo.';
  }
}

carregar();
</script>
</body>
</html>
)HTML";


// =====================================================================
//  CHURRASCO: um cartão por mesa, um botão pra despachar
// =====================================================================
// A tela do churrasqueiro é um cartão por mesa, na ordem de chegada,
// com a quantidade de pratos e os churrascos da mesa (só leitura).
// Ficou pronto, ele clica no botão "✔ Despachar pra cozinha" do
// cartão: todas as carnes da mesa são marcadas despachadas (campo
// "despachado" dos itens, mantido por compatibilidade),
// churrascoFeito vira true e a cozinha recebe o alerta "pode
// preparar o arroz", sabendo que é pra montar aquele pedido.

int totalChurrasco(const Pedido& p) {
  int total = 0;
  for (auto &i : p.itens)
    if (i.categoria == CATEGORIA_CHURRASCO) total += i.qtd;
  return total;
}

int despachadoChurrasco(const Pedido& p) {
  int total = 0;
  for (auto &i : p.itens)
    if (i.categoria == CATEGORIA_CHURRASCO)
      total += min(i.despachado, i.qtd);
  return total;
}

// Recalcula churrascoFeito a partir das unidades despachadas.
// Retorna true só quando ACABOU de completar (momento de avisar
// a cozinha); pedido sem churrasco nunca fica "feito".
bool atualizarChurrascoFeito(Pedido& p) {
  int total = totalChurrasco(p);
  bool feito = total > 0 && despachadoChurrasco(p) >= total;
  bool virouAgora = feito && !p.churrascoFeito;
  p.churrascoFeito = feito;
  return virouAgora;
}


// =====================================================================
//  HORA CERTA (NTP) E PREÇO DO MOMENTO DO PEDIDO
// =====================================================================
// Quando o ESP32 está na rede do restaurante com internet, ele busca
// a hora certa (NTP, fuso America/Fortaleza = UTC-3) pra carimbar
// cada pedido e montar o relatório do dia. Sem internet, o sistema
// funciona igual — só não sabe a data/hora (relatório mostra os
// pedidos desde a última limpeza e avisa).

bool ntpConfigurado = false;

void configurarNtp() {
  if (ntpConfigurado) return;
  configTime(-3 * 3600, 0, "pool.ntp.org", "time.nist.gov");
  ntpConfigurado = true;
}

// Epoch (segundos) se a hora já sincronizou; 0 se ainda não.
long horaAtualEpoch() {
  time_t agora = time(nullptr);
  return (agora > 1700000000) ? (long)agora : 0;
}

String dataTexto(long epoch) {          // "13/12/2026"
  if (epoch <= 0) return "";
  time_t t = (time_t)epoch;
  struct tm tmInfo;
  localtime_r(&t, &tmInfo);
  char buf[16];
  snprintf(buf, sizeof(buf), "%02d/%02d/%04d",
           tmInfo.tm_mday, tmInfo.tm_mon + 1, tmInfo.tm_year + 1900);
  return String(buf);
}

String horaTexto(long epoch) {          // "13/12/2026 19:42"
  if (epoch <= 0) return "";
  time_t t = (time_t)epoch;
  struct tm tmInfo;
  localtime_r(&t, &tmInfo);
  char buf[24];
  snprintf(buf, sizeof(buf), "%02d/%02d/%04d %02d:%02d",
           tmInfo.tm_mday, tmInfo.tm_mon + 1, tmInfo.tm_year + 1900,
           tmInfo.tm_hour, tmInfo.tm_min);
  return String(buf);
}

float totalDoPedido(const Pedido& p) {
  float total = 0;
  for (auto &i : p.itens) total += i.qtd * i.preco;
  return total;
}

// Preço/categoria OFICIAIS do cardápio no momento do pedido: o
// relatório usa o preço gravado no pedido, então mudar o cardápio
// depois não altera as vendas já feitas. Retorna false se o item
// não estiver no cardápio (aí vale o que a tela do garçom mandou).
bool precoDoCardapio(const String& nome, float& preco, String& categoria) {
  JsonDocument doc;
  if (deserializeJson(doc, cardapioJson) != DeserializationError::Ok)
    return false;
  for (JsonObject io : doc["itens"].as<JsonArray>()) {
    if (nome == (io["nome"] | "")) {
      preco = io["preco"] | 0.0;
      categoria = io["categoria"] | "";
      return true;
    }
  }
  return false;
}

// =====================================================================
//  PERSISTÊNCIA (LittleFS)
// =====================================================================

void salvarCardapio() {
  File f = LittleFS.open("/cardapio.json", "w");
  if (f) { f.print(cardapioJson); f.close(); }
}

void carregarCardapio() {
  if (LittleFS.exists("/cardapio.json")) {
    File f = LittleFS.open("/cardapio.json", "r");
    if (f) { cardapioJson = f.readString(); f.close(); }
  }
  if (cardapioJson.length() < 10) {   // primeira vez: usa o padrão
    cardapioJson = FPSTR(CARDAPIO_PADRAO);
    salvarCardapio();
  }
}

void salvarPedidos() {
  JsonDocument doc;
  doc["proximoNumero"] = proximoNumero;
  JsonArray arr = doc["pedidos"].to<JsonArray>();
  for (auto &p : pedidos) {
    JsonObject o = arr.add<JsonObject>();
    o["numero"] = p.numero;
    o["mesa"] = p.mesa;
    o["pratos"] = p.pratos;
    o["tipo"] = p.tipo;
    o["obs"] = p.obs;
    o["estado"] = p.estado;
    o["pronto"] = (p.estado != "pendente");  // compatibilidade
    o["churrascoFeito"] = p.churrascoFeito;
    o["criadoEmEpoch"] = p.criadoEmEpoch;  // data/hora real (0 = sem NTP)
    o["impresso"] = p.impresso;            // ticket já impresso
    o["impressaoExcluida"] = p.impressaoExcluida;  // fora da fila de impressão
    // Guarda há quantos segundos o pedido entrou, pra recuperar o
    // tempo de espera depois de um reinício (aproximado).
    o["esperaSeg"] = (millis() - p.criadoEmMs) / 1000;
    JsonArray itens = o["itens"].to<JsonArray>();
    for (auto &i : p.itens) {
      JsonObject io = itens.add<JsonObject>();
      io["nome"] = i.nome;
      io["qtd"] = i.qtd;
      io["preco"] = i.preco;
      io["categoria"] = i.categoria;
      io["despachado"] = i.despachado;  // unidades já saídas da brasa
    }
  }
  File f = LittleFS.open("/pedidos.json", "w");
  if (f) { serializeJson(doc, f); f.close(); }
}

void carregarPedidos() {
  if (!LittleFS.exists("/pedidos.json")) return;
  File f = LittleFS.open("/pedidos.json", "r");
  if (!f) return;
  JsonDocument doc;
  if (deserializeJson(doc, f) == DeserializationError::Ok) {
    proximoNumero = doc["proximoNumero"] | 1;
    for (JsonObject o : doc["pedidos"].as<JsonArray>()) {
      Pedido p;
      p.numero = o["numero"] | 0;
      p.mesa = o["mesa"] | 0;
      p.pratos = o["pratos"] | 1;
      p.tipo = (String(o["tipo"] | "local") == "levar") ? "levar" : "local";
      p.obs = o["obs"] | "";
      // Pedidos antigos (sem "estado") carregam pelo campo "pronto":
      // pronto=true vira concluído, pronto=false vira pendente.
      p.estado = o["estado"] | ((o["pronto"] | false) ? "concluido" : "pendente");
      if (p.estado != "pendente" && p.estado != "pronto-buscar" &&
          p.estado != "concluido") p.estado = "pendente";
      p.pronto = (p.estado != "pendente");
      p.churrascoFeito = o["churrascoFeito"] | false;
      p.criadoEmEpoch = o["criadoEmEpoch"] | 0L;
      p.impresso = o["impresso"] | false;
      p.impressaoExcluida = o["impressaoExcluida"] | false;
      unsigned long esperaSeg = o["esperaSeg"] | 0;
      p.criadoEmMs = millis() - esperaSeg * 1000UL;
      for (JsonObject io : o["itens"].as<JsonArray>()) {
        ItemPedido i;
        i.nome = io["nome"] | "";
        i.qtd = io["qtd"] | 1;
        i.preco = io["preco"] | 0.0;
        i.categoria = io["categoria"] | "";
        // Pedidos antigos não têm "despachado": se o churrasco já
        // estava marcado feito, considera tudo despachado.
        i.despachado = io["despachado"] |
          ((p.churrascoFeito && i.categoria == CATEGORIA_CHURRASCO)
             ? i.qtd : 0);
        if (i.despachado < 0) i.despachado = 0;
        if (i.despachado > i.qtd) i.despachado = i.qtd;
        p.itens.push_back(i);
      }
      atualizarChurrascoFeito(p);  // coerência com as unidades salvas
      pedidos.push_back(p);
    }
  }
  f.close();
}

// Mantém só os últimos pedidos. Pendentes e prontos pra buscar
// (garçom ainda não retirou) nunca são apagados — só concluídos.
void limparPedidosAntigos() {
  while ((int)pedidos.size() > MAX_PEDIDOS_GUARDADOS) {
    auto it = pedidos.begin();
    while (it != pedidos.end() && it->estado != "concluido") ++it;
    if (it == pedidos.end()) break;   // nenhum concluído: mantém todos
    pedidos.erase(it);
  }
}

// =====================================================================
//  ROTAS / API
// =====================================================================

void responderJson(const String& json) {
  server.send(200, "application/json", json);
}

void rotaNovoPedido() {
  JsonDocument doc;
  if (deserializeJson(doc, server.arg("plain")) != DeserializationError::Ok) {
    server.send(400, "application/json", "{\"erro\":\"JSON invalido\"}");
    return;
  }
  Pedido p;
  p.numero = proximoNumero++;
  p.mesa = doc["mesa"] | 0;
  p.pratos = doc["pratos"] | 1;
  if (p.pratos < 1) p.pratos = 1;
  if (p.pratos > 50) p.pratos = 50;
  p.tipo = (String(doc["tipo"] | "local") == "levar") ? "levar" : "local";
  p.obs = doc["obs"] | "";
  p.estado = "pendente";
  p.pronto = false;
  p.churrascoFeito = false;
  p.impresso = false;
  p.impressaoExcluida = false;
  p.criadoEmMs = millis();
  p.criadoEmEpoch = horaAtualEpoch();  // carimbo pro relatório (0 sem NTP)
  for (JsonObject io : doc["itens"].as<JsonArray>()) {
    ItemPedido i;
    i.nome = io["nome"] | "";
    i.qtd = io["qtd"] | 1;
    i.preco = io["preco"] | 0.0;
    i.categoria = io["categoria"] | "";
    // Preço oficial do cardápio AGORA, gravado no pedido: mudar o
    // cardápio depois não muda o relatório das vendas já feitas.
    float precoOficial; String categoriaOficial;
    if (precoDoCardapio(i.nome, precoOficial, categoriaOficial)) {
      i.preco = precoOficial;
      if (categoriaOficial.length() > 0) i.categoria = categoriaOficial;
    }
    i.despachado = 0;   // nada saiu da brasa ainda
    if (i.qtd > 0 && i.nome.length() > 0) p.itens.push_back(i);
  }
  if (p.mesa <= 0 || p.itens.empty()) {
    proximoNumero--;
    server.send(400, "application/json", "{\"erro\":\"Pedido vazio ou sem mesa\"}");
    return;
  }
  pedidos.push_back(p);
  limparPedidosAntigos();
  salvarPedidos();

  // Avisa no hardware (buzzer + LED por ~2 segundos)
  avisoAteMs = millis() + 2000;

  Serial.printf("Novo pedido nº %d — Mesa %d, %d pratos (%d itens)\n",
                p.numero, p.mesa, p.pratos, (int)p.itens.size());
  responderJson("{\"numero\":" + String(p.numero) + "}");
}

void rotaListarPedidos() {
  JsonDocument doc;
  // A tela do churrasco (e o alerta na cozinha) filtram por esta categoria
  doc["categoriaChurrasco"] = CATEGORIA_CHURRASCO;
  doc["proximoNumero"] = proximoNumero;  // pro Admin mostrar/zerar a contagem
  JsonArray arr = doc["pedidos"].to<JsonArray>();
  for (auto &p : pedidos) {
    JsonObject o = arr.add<JsonObject>();
    o["numero"] = p.numero;
    o["mesa"] = p.mesa;
    o["pratos"] = p.pratos;
    o["tipo"] = p.tipo;
    o["obs"] = p.obs;
    o["estado"] = p.estado;                  // pendente | pronto-buscar | concluido
    o["pronto"] = (p.estado != "pendente");  // compatibilidade
    o["churrascoFeito"] = p.churrascoFeito;
    o["impresso"] = p.impresso;
    o["impressaoExcluida"] = p.impressaoExcluida;
    o["hora"] = horaTexto(p.criadoEmEpoch);   // "" se sem NTP
    o["total"] = totalDoPedido(p);
    o["esperaSeg"] = (millis() - p.criadoEmMs) / 1000;
    JsonArray itens = o["itens"].to<JsonArray>();
    for (auto &i : p.itens) {
      JsonObject io = itens.add<JsonObject>();
      io["nome"] = i.nome;
      io["qtd"] = i.qtd;
      io["preco"] = i.preco;
      io["categoria"] = i.categoria;
      io["despachado"] = i.despachado;  // progresso da fila do churrasco
    }
  }
  String saida;
  serializeJson(doc, saida);
  responderJson(saida);
}

// Cozinha terminou e chama o garçom: pendente -> pronto-buscar.
// O pedido sai da fila da cozinha e aparece na tela do garçom em
// "🔔 Prontos pra buscar" até ele confirmar a retirada.
void rotaPedidoProntoBuscar() {
  JsonDocument doc;
  deserializeJson(doc, server.arg("plain"));
  int numero = doc["numero"] | 0;
  for (auto &p : pedidos) {
    if (p.numero == numero && p.estado == "pendente") {
      p.estado = "pronto-buscar";
      p.pronto = true;
      avisoAteMs = millis() + 2000;   // buzzer/LED chamando o garçom
    }
  }
  limparPedidosAntigos();
  salvarPedidos();
  responderJson("{\"ok\":true}");
}

// Garçom retirou o prato: pronto-buscar -> concluido (de vez).
void rotaPedidoRetirado() {
  JsonDocument doc;
  deserializeJson(doc, server.arg("plain"));
  int numero = doc["numero"] | 0;
  for (auto &p : pedidos) {
    if (p.numero == numero && p.estado == "pronto-buscar") {
      p.estado = "concluido";
      p.pronto = true;
    }
  }
  limparPedidosAntigos();
  salvarPedidos();
  responderJson("{\"ok\":true}");
}

// Despacha UMA unidade de carne — rota mantida por compatibilidade;
// a tela do churrasco não clica mais item por item (usa o botão
// "✔ Despachar pra cozinha", que chama rotaChurrascoFeito).
// Corpo: {"numero": <pedido>, "item": <índice do item>}
// (ou {"numero": ..., "nome": "Alcatra na brasa"}). Quando sai a
// última unidade do pedido, churrascoFeito vira true e a cozinha
// recebe o alerta "🔥 Churrasco pronto — pode preparar o arroz!".
// NÃO conclui o pedido: ele continua pendente na cozinha até ela
// chamar o garçom pra buscar.
void rotaChurrascoDespachar() {
  JsonDocument doc;
  deserializeJson(doc, server.arg("plain"));
  int numero = doc["numero"] | 0;
  int itemIdx = doc["item"] | -1;
  String nome = doc["nome"] | "";
  bool despachou = false;
  bool virouCompleto = false;
  int mesa = 0;
  int restantes = 0;
  for (auto &p : pedidos) {
    if (p.numero != numero || p.estado != "pendente") continue;
    mesa = p.mesa;
    ItemPedido* alvo = nullptr;
    if (itemIdx >= 0 && itemIdx < (int)p.itens.size()) {
      ItemPedido& i = p.itens[itemIdx];
      if (i.categoria == CATEGORIA_CHURRASCO && i.despachado < i.qtd)
        alvo = &i;
    }
    if (!alvo && nome.length() > 0) {
      for (auto &i : p.itens) {
        if (i.categoria == CATEGORIA_CHURRASCO && i.nome == nome &&
            i.despachado < i.qtd) { alvo = &i; break; }
      }
    }
    if (alvo) { alvo->despachado++; despachou = true; }
    virouCompleto = atualizarChurrascoFeito(p);
    restantes = totalChurrasco(p) - despachadoChurrasco(p);
    if (virouCompleto) avisoAteMs = millis() + 2000;  // buzzer/LED
    break;
  }
  salvarPedidos();
  // "churrascoFeito" aqui = acabou de completar com este clique
  // (é o momento de a tela mostrar "cozinha avisada").
  responderJson(String("{\"ok\":") + (despachou ? "true" : "false") +
                ",\"mesa\":" + String(mesa) +
                ",\"restantes\":" + String(restantes) +
                ",\"churrascoFeito\":" +
                (virouCompleto ? "true" : "false") + "}");
}

// Botão "✔ Despachar pra cozinha" da tela do churrasco: confirma
// TODAS as carnes daquela mesa de uma vez. O cartão sai da tela do
// churrasqueiro e a cozinha recebe o alerta "🔥 Churrasco pronto —
// pode preparar o arroz!", sabendo que é pra montar aquele pedido.
// NÃO conclui o pedido: ele continua pendente na cozinha até ela
// chamar o garçom pra buscar. Corpo: {"numero": <pedido>}.
void rotaChurrascoFeito() {
  JsonDocument doc;
  deserializeJson(doc, server.arg("plain"));
  int numero = doc["numero"] | 0;
  bool virouCompleto = false;
  int mesa = 0;
  for (auto &p : pedidos) {
    if (p.numero == numero && p.estado == "pendente") {
      mesa = p.mesa;
      for (auto &i : p.itens)
        if (i.categoria == CATEGORIA_CHURRASCO) i.despachado = i.qtd;
      virouCompleto = atualizarChurrascoFeito(p);
      if (virouCompleto)
        avisoAteMs = millis() + 2000;   // buzzer/LED avisando a cozinha
    }
  }
  salvarPedidos();
  // "churrascoFeito" aqui = acabou de completar com este clique
  // (é o momento de a tela mostrar "cozinha avisada").
  responderJson(String("{\"ok\":true,\"mesa\":") + String(mesa) +
                ",\"churrascoFeito\":" +
                (virouCompleto ? "true" : "false") + "}");
}


// Tela da impressora confirmou que o ticket saiu: marca pra não
// imprimir o mesmo pedido de novo ao recarregar a página.
void rotaPedidoImpresso() {
  JsonDocument doc;
  deserializeJson(doc, server.arg("plain"));
  int numero = doc["numero"] | 0;
  for (auto &p : pedidos)
    if (p.numero == numero) p.impresso = true;
  salvarPedidos();
  responderJson("{\"ok\":true}");
}

// Tela da impressora tirou o ticket da fila ("Excluir da fila" ou
// "Limpar fila"): marca pra não imprimir, sem apagar o pedido —
// ele continua na cozinha e no relatório. Com {"todos":true},
// limpa todas as pendentes (não impressas e não concluídas).
void rotaExcluirImpressao() {
  JsonDocument doc;
  deserializeJson(doc, server.arg("plain"));
  int numero = doc["numero"] | 0;
  bool todos = doc["todos"] | false;
  for (auto &p : pedidos) {
    if (todos) {
      if (!p.impresso && p.estado != "concluido") p.impressaoExcluida = true;
    } else if (p.numero == numero) {
      p.impressaoExcluida = true;
    }
  }
  salvarPedidos();
  responderJson("{\"ok\":true}");
}

// ZERAR A CONTAGEM (botão no Admin): o próximo pedido volta a ser
// o nº 1. Só zera se NÃO houver pedido aberto (pendente ou pronto
// pra buscar) — assim nunca existem dois pedidos abertos com o
// mesmo número, e cozinha/churrasco/impressão não confundem nada.
// Os concluídos ficam como estão (relatório intacto), só com
// números que podem se repetir em relação aos novos.
void rotaZerarContagem() {
  int abertos = 0;
  for (auto &p : pedidos)
    if (p.estado != "concluido") abertos++;
  if (abertos > 0) {
    server.send(409, "application/json",
      "{\"erro\":\"Não dá pra zerar agora: há " + String(abertos) +
      " pedido(s) aberto(s). Conclua todos primeiro.\",\"abertos\":" +
      String(abertos) + "}");
    return;
  }
  proximoNumero = 1;
  salvarPedidos();  // contador persiste no LittleFS
  Serial.println("Contagem de pedidos zerada — próximo será o nº 1");
  responderJson("{\"ok\":true,\"proximoNumero\":1}");
}

// RELATÓRIO DO DIA: soma só pedidos CONCLUÍDOS (garçom já retirou),
// pelos preços gravados no momento de cada pedido. Com NTP, conta
// só os de hoje (pedido sem carimbo de hora entra e gera aviso).
// Sem NTP, conta os concluídos desde a última limpeza e avisa.
void rotaRelatorio() {
  long agora = horaAtualEpoch();
  bool temHora = agora > 0;
  String hoje = dataTexto(agora);

  JsonDocument doc;
  doc["temHora"] = temHora;
  doc["dataHoje"] = hoje;

  float totalVendido = 0;
  int qtdPedidos = 0;
  int pendentes = 0;
  int semHora = 0;
  // Agregados simples (poucos itens/mesas: busca linear resolve)
  struct AggItem { String nome; int qtd; float total; };
  struct AggMesa { int mesa; int pedidos; float total; };
  std::vector<AggItem> aggItens;
  std::vector<AggMesa> aggMesas;
  JsonArray arrPedidos = doc["pedidos"].to<JsonArray>();

  for (auto &p : pedidos) {
    if (p.estado != "concluido") { pendentes++; continue; }
    if (temHora && p.criadoEmEpoch > 0 &&
        dataTexto(p.criadoEmEpoch) != hoje) continue;  // outro dia
    if (p.criadoEmEpoch <= 0) semHora++;
    float total = totalDoPedido(p);
    totalVendido += total;
    qtdPedidos++;

    JsonObject o = arrPedidos.add<JsonObject>();
    o["numero"] = p.numero;
    o["mesa"] = p.mesa;
    o["pratos"] = p.pratos;
    o["tipo"] = p.tipo;
    o["hora"] = horaTexto(p.criadoEmEpoch);
    o["total"] = total;

    bool achouMesa = false;
    for (auto &m : aggMesas)
      if (m.mesa == p.mesa) { m.pedidos++; m.total += total; achouMesa = true; }
    if (!achouMesa) aggMesas.push_back({p.mesa, 1, total});

    for (auto &i : p.itens) {
      bool achou = false;
      for (auto &a : aggItens)
        if (a.nome == i.nome) {
          a.qtd += i.qtd; a.total += i.qtd * i.preco; achou = true;
        }
      if (!achou) aggItens.push_back({i.nome, i.qtd, i.qtd * i.preco});
    }
  }

  // Ranking: mais vendidos primeiro; mesas em ordem crescente
  std::sort(aggItens.begin(), aggItens.end(),
            [](const AggItem& a, const AggItem& b) { return a.qtd > b.qtd; });
  std::sort(aggMesas.begin(), aggMesas.end(),
            [](const AggMesa& a, const AggMesa& b) { return a.mesa < b.mesa; });

  doc["totalVendido"] = totalVendido;
  doc["qtdPedidos"] = qtdPedidos;
  doc["ticketMedio"] = qtdPedidos > 0 ? totalVendido / qtdPedidos : 0;
  doc["pendentes"] = pendentes;
  if (!temHora)
    doc["aviso"] = "O ESP32 está sem a hora certa (sem internet pra "
                   "sincronizar). O relatório mostra os pedidos "
                   "concluídos desde a última limpeza/fechamento.";
  else if (semHora > 0)
    doc["aviso"] = String(semHora) + " pedido(s) sem carimbo de hora "
                   "(feitos antes da sincronização) entraram na conta.";
  else
    doc["aviso"] = "";

  JsonArray arrItens = doc["itens"].to<JsonArray>();
  for (auto &a : aggItens) {
    JsonObject o = arrItens.add<JsonObject>();
    o["nome"] = a.nome; o["qtd"] = a.qtd; o["total"] = a.total;
  }
  JsonArray arrMesas = doc["mesas"].to<JsonArray>();
  for (auto &m : aggMesas) {
    JsonObject o = arrMesas.add<JsonObject>();
    o["mesa"] = m.mesa; o["pedidos"] = m.pedidos; o["total"] = m.total;
  }

  String saida;
  serializeJson(doc, saida);
  responderJson(saida);
}

// FECHAR O DIA: apaga os pedidos concluídos (depois de salvar/
// imprimir o relatório). Pendentes e prontos pra buscar ficam.
void rotaFecharDia() {
  int removidos = 0;
  std::vector<Pedido> restantes;
  for (auto &p : pedidos) {
    if (p.estado == "concluido") removidos++;
    else restantes.push_back(p);
  }
  pedidos = restantes;
  salvarPedidos();
  Serial.printf("Dia fechado: %d pedidos concluídos removidos.\n", removidos);
  responderJson("{\"ok\":true,\"removidos\":" + String(removidos) + "}");
}

void rotaSalvarCardapio() {
  String corpo = server.arg("plain");
  JsonDocument doc;
  if (deserializeJson(doc, corpo) != DeserializationError::Ok ||
      !doc["itens"].is<JsonArray>()) {
    server.send(400, "application/json", "{\"erro\":\"Cardapio invalido\"}");
    return;
  }
  cardapioJson = corpo;
  salvarCardapio();
  responderJson("{\"ok\":true}");
}

// =====================================================================
//  WI-FI: rede normal do restaurante (STA) + emergência
// =====================================================================
//
// O ESP32 entra na rede Wi-Fi que já existe no restaurante, igual a
// um celular. Todo mundo na mesma rede acessa as telas pelo endereço
// http://restaurante.local (mDNS) ou pelo IP mostrado no Serial.
//
// Se não conseguir conectar em ~20s (rede fora do ar, senha trocada,
// roteador longe...), ele abre a rede de emergência
// "Restaurante-Config" — a equipe conecta nela e acessa as telas em
// http://192.168.4.1 — e continua tentando voltar pra rede do
// restaurante a cada 15s. Quando consegue, a rede de emergência
// desliga sozinha.

bool apEmergenciaLigado = false;
unsigned long ultimaTentativaWifiMs = 0;

void iniciarMdns() {
  MDNS.end();
  if (MDNS.begin(NOME_MDNS)) {
    MDNS.addService("http", "tcp", 80);
    Serial.printf("Endereço fácil: http://%s.local\n", NOME_MDNS);
  } else {
    Serial.println("mDNS não iniciou — use o IP abaixo.");
  }
}

void anunciarEnderecos() {
  Serial.print("Conectado na rede do restaurante! IP: ");
  Serial.println(WiFi.localIP());
  Serial.printf("  Inicial:   http://%s.local/  (ou http://%s/)\n",
                NOME_MDNS, WiFi.localIP().toString().c_str());
  Serial.printf("  Garçom:    http://%s.local/garcom\n", NOME_MDNS);
  Serial.printf("  Cozinha:   http://%s.local/cozinha\n", NOME_MDNS);
  Serial.printf("  Churrasco: http://%s.local/churrasco\n", NOME_MDNS);
  Serial.printf("  Admin:     http://%s.local/admin\n", NOME_MDNS);
  Serial.printf("  Impressora:http://%s.local/impressora\n", NOME_MDNS);
  Serial.printf("  Relatório: http://%s.local/relatorio\n", NOME_MDNS);
}

void ligarApEmergencia() {
  if (apEmergenciaLigado) return;
  WiFi.mode(WIFI_AP_STA);   // emergência ligada + continua tentando a rede
  WiFi.softAP(AP_EMERGENCIA_NOME);
  apEmergenciaLigado = true;
  Serial.printf("Rede de emergência ligada: %s -> http://192.168.4.1\n",
                AP_EMERGENCIA_NOME);
}

void desligarApEmergencia() {
  if (!apEmergenciaLigado) return;
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_STA);
  apEmergenciaLigado = false;
  Serial.println("Rede de emergência desligada (rede do restaurante OK).");
}

// Tenta entrar na rede do restaurante esperando até timeoutMs.
// Retorna true se conectou.
bool conectarNaRede(unsigned long timeoutMs) {
  WiFi.mode(apEmergenciaLigado ? WIFI_AP_STA : WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_SENHA);
  Serial.printf("Conectando na rede \"%s\"", WIFI_SSID);
  unsigned long inicio = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - inicio < timeoutMs) {
    delay(250);
    Serial.print(".");
  }
  Serial.println();
  return WiFi.status() == WL_CONNECTED;
}

// Chamado no loop: mantém a conexão e a rede de emergência em dia,
// sem travar o servidor.
void gerenciarWifi() {
  if (WiFi.status() == WL_CONNECTED) {
    if (apEmergenciaLigado) {   // voltou pra rede do restaurante
      desligarApEmergencia();
      iniciarMdns();
      configurarNtp();
      anunciarEnderecos();
    }
    return;
  }
  // Sem conexão: garante a rede de emergência e tenta de novo a cada 15s
  ligarApEmergencia();
  if (millis() - ultimaTentativaWifiMs > 15000) {
    ultimaTentativaWifiMs = millis();
    Serial.printf("Tentando reconectar na rede \"%s\"...\n", WIFI_SSID);
    WiFi.begin(WIFI_SSID, WIFI_SENHA);
  }
}

// =====================================================================
//  SETUP E LOOP
// =====================================================================

void setup() {
  Serial.begin(115200);

  if (USAR_BUZZER_LED) {
    pinMode(PINO_BUZZER, OUTPUT);
    pinMode(PINO_LED, OUTPUT);
    digitalWrite(PINO_BUZZER, LOW);
    digitalWrite(PINO_LED, LOW);
  }

  if (!LittleFS.begin(true)) {
    Serial.println("Erro ao montar o LittleFS!");
  }
  carregarCardapio();
  carregarPedidos();

  // Entra na rede Wi-Fi normal do restaurante (espera até ~20s).
  // Se não der, abre a rede de emergência e segue tentando no loop.
  if (conectarNaRede(20000)) {
    iniciarMdns();
    configurarNtp();   // hora certa pro relatório (se tiver internet)
    anunciarEnderecos();
  } else {
    Serial.println("Não consegui entrar na rede do restaurante.");
    Serial.println("Confira WIFI_SSID / WIFI_SENHA no topo do sketch.");
    ligarApEmergencia();
    ultimaTentativaWifiMs = millis();
    WiFi.begin(WIFI_SSID, WIFI_SENHA);   // continua tentando em segundo plano
  }

  // Páginas
  server.on("/", HTTP_GET, []() {               // página inicial: escolha da estação
    server.send_P(200, "text/html", PAGINA_INICIAL);
  });
  server.on("/garcom", HTTP_GET, []() {          // tela do garçom
    server.send_P(200, "text/html", PAGINA_GARCOM);
  });
  server.on("/cozinha", HTTP_GET, []() {
    server.send_P(200, "text/html", PAGINA_COZINHA);
  });
  server.on("/churrasco", HTTP_GET, []() {
    server.send_P(200, "text/html", PAGINA_CHURRASCO);
  });
  server.on("/admin", HTTP_GET, []() {
    server.send_P(200, "text/html", PAGINA_ADMIN);
  });
  server.on("/impressora", HTTP_GET, []() {
    server.send_P(200, "text/html", PAGINA_IMPRESSORA);
  });
  server.on("/relatorio", HTTP_GET, []() {
    server.send_P(200, "text/html", PAGINA_RELATORIO);
  });

  // API
  server.on("/api/cardapio", HTTP_GET, []() { responderJson(cardapioJson); });
  server.on("/api/cardapio", HTTP_POST, rotaSalvarCardapio);
  server.on("/api/pedido", HTTP_POST, rotaNovoPedido);
  server.on("/api/pedidos", HTTP_GET, rotaListarPedidos);
  server.on("/api/pedido/pronto-buscar", HTTP_POST, rotaPedidoProntoBuscar);
  server.on("/api/pedido/pronto", HTTP_POST, rotaPedidoProntoBuscar);  // nome antigo
  server.on("/api/pedido/retirado", HTTP_POST, rotaPedidoRetirado);
  server.on("/api/pedido/churrasco-despachar", HTTP_POST, rotaChurrascoDespachar);
  server.on("/api/pedido/churrasco-feito", HTTP_POST, rotaChurrascoFeito);  // botão "Despachar pra cozinha"
  server.on("/api/pedido/impresso", HTTP_POST, rotaPedidoImpresso);
  server.on("/api/pedido/excluir-impressao", HTTP_POST, rotaExcluirImpressao);
  server.on("/api/relatorio", HTTP_GET, rotaRelatorio);
  server.on("/api/relatorio/fechar-dia", HTTP_POST, rotaFecharDia);
  server.on("/api/admin/zerar-contagem", HTTP_POST, rotaZerarContagem);

  // Qualquer outro endereço -> página inicial
  server.onNotFound([]() {
    server.sendHeader("Location", "/", true);
    server.send(302, "text/plain", "");
  });

  server.begin();
  Serial.println("Sistema de pedidos no ar!");
}

void loop() {
  gerenciarWifi();
  server.handleClient();

  // Buzzer + LED piscando enquanto durar o aviso de pedido novo
  if (USAR_BUZZER_LED) {
    if (millis() < avisoAteMs) {
      bool ligado = (millis() / 250) % 2 == 0;   // pisca a cada 250ms
      digitalWrite(PINO_BUZZER, ligado ? HIGH : LOW);
      digitalWrite(PINO_LED, ligado ? HIGH : LOW);
    } else {
      digitalWrite(PINO_BUZZER, LOW);
      digitalWrite(PINO_LED, LOW);
    }
  }
}
