using System.Windows.Controls;
using SoundBridge.Gui.ViewModels;

namespace SoundBridge.Gui.Views;

public partial class CalibrationView : UserControl
{
    public CalibrationView()
    {
        InitializeComponent();
    }

    private void OfflineBadge_Click(object sender, System.Windows.RoutedEventArgs e)
    {
        if (sender is Button button
            && button.DataContext is DeviceViewModel device
            && DataContext is CalibrationViewModel viewModel)
        {
            viewModel.TryReconnectOutput(device);
        }
    }
}
